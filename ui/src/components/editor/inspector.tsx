import { Braces, Plus, Trash2 } from 'lucide-react'
import { lazy, Suspense, useState, type ReactNode } from 'react'

import { Button } from '@/components/ui/button'
import { Dialog, DialogContent, DialogDescription, DialogTitle } from '@/components/ui/dialog'
import { Input } from '@/components/ui/input'
import { Switch } from '@/components/ui/switch'
import { Tabs, TabsContent, TabsList, TabsTrigger } from '@/components/ui/tabs'
import { Textarea } from '@/components/ui/textarea'
import type { NodeType } from '@/lib/api'
import { labelOf, type DefNode } from '@/lib/graph'
import { blank, isExpr, itemsOf, kindOf, labelize, segments, setKey, toExpr, type Schema } from '@/lib/params'
import { useLastRun, usePreview } from '@/lib/queries'

const CodeEditor = lazy(() => import('./code-editor'))

type Params = Record<string, unknown>

/** Double-clicked node's drawer: last run's input | parameters & settings | last run's output. */
export function Inspector(props: {
  workflowId: string
  node: DefNode
  type: NodeType | undefined
  onChange: (n: DefNode) => void
  onClose: () => void
}) {
  const { node, onChange } = props
  const run = useLastRun(props.workflowId, node.id)
  const sample = run.data?.input[0]?.json ?? {}
  const schema = (props.type?.parameters ?? {}) as Schema
  const params = node.parameters ?? {}
  const setParam = (k: string, v: unknown) => onChange({ ...node, parameters: setKey(params, k, v) })

  // Narrow screens: one pane at a time, by tab. md and up: all three side by side.
  const pane =
    'flex min-h-0 flex-col overflow-auto data-[state=inactive]:hidden md:data-[state=inactive]:flex'
  return (
    <Dialog open onOpenChange={(o) => !o && props.onClose()}>
      <DialogContent className="flex h-[90svh] flex-col gap-3 p-3 sm:max-w-[min(96vw,1400px)] max-sm:h-svh max-sm:max-w-full max-sm:rounded-none">
        <div className="flex items-center gap-2 pr-8">
          <DialogTitle className="sr-only">{node.name}</DialogTitle>
          <Input
            aria-label="Node name"
            value={node.name}
            onChange={(e) => onChange({ ...node, name: e.target.value })}
            className="max-w-xs font-medium"
          />
          <DialogDescription className="text-xs">{labelOf(node.type)}</DialogDescription>
        </div>
        <Tabs defaultValue="parameters" className="min-h-0 flex-1">
          <TabsList className="md:hidden">
            <TabsTrigger value="input">Input</TabsTrigger>
            <TabsTrigger value="parameters">Parameters</TabsTrigger>
            <TabsTrigger value="output">Output</TabsTrigger>
          </TabsList>
          <div className="flex min-h-0 flex-1 gap-3">
            {/* ponytail: CSS resize handles; a drag splitter if people want snap points. */}
            <TabsContent
              value="input"
              forceMount
              className={`${pane} md:w-72 md:resize-x md:border-r md:pr-3`}
            >
              <Items title="Input" items={run.data?.input} />
            </TabsContent>
            <TabsContent value="parameters" forceMount className={`${pane} min-w-0 flex-1`}>
              <Tabs defaultValue="params" className="min-h-0">
                <TabsList>
                  <TabsTrigger value="params">Parameters</TabsTrigger>
                  <TabsTrigger value="settings">Settings</TabsTrigger>
                </TabsList>
                <TabsContent value="params" className="flex flex-col gap-4 pb-4">
                  {Object.entries(schema.properties ?? {}).map(([k, s]) => (
                    <Field
                      key={k}
                      label={labelize(k)}
                      required={schema.required?.includes(k)}
                      schema={s}
                      value={params[k]}
                      onChange={(v) => setParam(k, v)}
                      sample={sample}
                    />
                  ))}
                  {!schema.properties && (
                    <p className="text-muted-foreground">This node has no parameters.</p>
                  )}
                </TabsContent>
                <TabsContent value="settings" className="flex flex-col gap-4 pb-4">
                  <Settings node={node} onChange={onChange} />
                </TabsContent>
              </Tabs>
            </TabsContent>
            <TabsContent
              value="output"
              forceMount
              className={`${pane} md:w-72 md:resize-x md:border-l md:pl-3`}
            >
              <Items title="Output" items={run.data?.output} />
            </TabsContent>
          </div>
        </Tabs>
      </DialogContent>
    </Dialog>
  )
}

// ponytail: plain JSON of the latest run; Tree/Table views and pinning are #50.
function Items({ title, items }: { title: string; items: { json?: unknown }[] | undefined }) {
  return (
    <section className="flex flex-col gap-2">
      <h3 className="font-medium">
        {title} {items && <span className="text-xs text-muted-foreground">· {items.length} items</span>}
      </h3>
      {items ? (
        <pre className="text-xs break-all whitespace-pre-wrap">
          {JSON.stringify(
            items.map((i) => i.json),
            null,
            2,
          )}
        </pre>
      ) : (
        <p className="text-xs text-muted-foreground">
          Test-run the workflow to see this node's {title.toLowerCase()}.
        </p>
      )}
    </section>
  )
}

function Settings({ node, onChange }: { node: DefNode; onChange: (n: DefNode) => void }) {
  const set = (k: keyof DefNode, v: unknown) => onChange(setKey(node, k, v))
  const num = (s: string) => (s === '' ? undefined : Number(s))
  return (
    <>
      <Row label="Retry on fail">
        <Switch
          aria-label="Retry on fail"
          checked={!!node.retryOnFail}
          onCheckedChange={(c) => set('retryOnFail', c)}
        />
      </Row>
      {node.retryOnFail && (
        <Row label="Max tries">
          <Input
            aria-label="Max tries"
            type="number"
            min={1}
            value={node.maxTries ?? 3}
            onChange={(e) => set('maxTries', num(e.target.value))}
          />
        </Row>
      )}
      <Row label="Timeout (ms, 0 = none)">
        <Input
          aria-label="Timeout"
          type="number"
          min={0}
          value={node.timeoutMs ?? 0}
          onChange={(e) => set('timeoutMs', num(e.target.value))}
        />
      </Row>
      <Row label="On error">
        <Select
          label="On error"
          value={node.onError ?? 'stop'}
          options={['stop', 'continue', 'errorPort']}
          onChange={(v) => set('onError', v ?? 'stop')}
        />
      </Row>
      <Row label="Notes">
        <Textarea
          aria-label="Notes"
          value={node.notes ?? ''}
          onChange={(e) => set('notes', e.target.value || undefined)}
        />
      </Row>
    </>
  )
}

/** A labelled control; aria-label on the control itself is what tests and screen readers use. */
function Row({ label, children, extra }: { label: string; children: ReactNode; extra?: ReactNode }) {
  return (
    <div className="flex flex-col gap-1.5">
      <div className="flex items-center justify-between gap-2">
        <span className="text-xs font-medium">{label}</span>
        {extra}
      </div>
      {children}
    </div>
  )
}

function Select(props: {
  value: string
  options: unknown[]
  onChange: (v: string | undefined) => void
  label?: string
}) {
  return (
    <select
      aria-label={props.label}
      value={props.value}
      onChange={(e) => props.onChange(e.target.value || undefined)}
      className="h-8 rounded-lg border border-input bg-transparent px-2 text-sm dark:bg-input/30"
    >
      <option value="">—</option>
      {props.options.map((o) => (
        <option key={String(o)} value={String(o)}>
          {String(o)}
        </option>
      ))}
    </select>
  )
}

type FieldProps = {
  label: string
  schema: Schema
  value: unknown
  onChange: (v: unknown) => void
  sample: unknown
  required?: boolean
}

/** One parameter: its Fixed control, or (toggle) an expression resolved per item. */
function Field(p: FieldProps) {
  const kind = kindOf(p.schema)
  // Code is JavaScript already; its {{ }} is not an expression.
  const [expr, setExpr] = useState(kind !== 'code' && isExpr(p.value))
  const label = `${p.label}${p.required ? ' *' : ''}`
  const toggle =
    kind === 'code' ? undefined : (
      <Button
        variant={expr ? 'secondary' : 'ghost'}
        size="xs"
        aria-pressed={expr}
        aria-label={`${p.label}: expression`}
        title={expr ? 'Expression (click for fixed)' : 'Fixed (click for expression)'}
        onClick={() => {
          // Into expression mode keeps the value as {{ literal }}; back to fixed starts empty.
          p.onChange(expr ? undefined : toExpr(p.value) || undefined)
          setExpr(!expr)
        }}
      >
        <Braces />
        {expr ? 'Expression' : 'Fixed'}
      </Button>
    )
  return (
    <Row label={label} extra={toggle}>
      {expr ? (
        <Expression
          label={p.label}
          value={toExpr(p.value)}
          onChange={(v) => p.onChange(v || undefined)}
          sample={p.sample}
        />
      ) : (
        <Fixed {...p} />
      )}
    </Row>
  )
}

function Fixed({ label, schema, value, onChange, sample }: FieldProps) {
  switch (kindOf(schema)) {
    case 'code':
      return (
        <Suspense fallback={<div className="h-80 animate-pulse rounded-lg border bg-muted" />}>
          <CodeEditor
            label={label}
            language="javascript"
            height={320}
            value={typeof value === 'string' ? value : ''}
            onChange={onChange}
          />
        </Suspense>
      )
    case 'string':
      return (
        <Input
          aria-label={label}
          value={typeof value === 'string' ? value : ''}
          onChange={(e) => onChange(e.target.value || undefined)}
        />
      )
    case 'number':
      return (
        <Input
          aria-label={label}
          type="number"
          min={schema.minimum}
          value={typeof value === 'number' ? value : ''}
          onChange={(e) => onChange(e.target.value === '' ? undefined : Number(e.target.value))}
        />
      )
    case 'boolean':
      return <Switch aria-label={label} checked={value === true} onCheckedChange={(c) => onChange(c)} />
    case 'options':
      return (
        <Select
          label={label}
          value={value == null ? '' : String(value)}
          options={schema.enum!}
          onChange={onChange}
        />
      )
    case 'group': {
      const obj = (value ?? {}) as Params
      return (
        <div className="flex flex-col gap-3 rounded-lg border p-3">
          {Object.entries(schema.properties!).map(([k, s]) => (
            <Field
              key={k}
              label={labelize(k)}
              required={schema.required?.includes(k)}
              schema={s}
              value={obj[k]}
              onChange={(v) => onChange(setKey(obj, k, v))}
              sample={sample}
            />
          ))}
        </div>
      )
    }
    case 'list': {
      const list = Array.isArray(value) ? value : []
      const item = itemsOf(schema)
      return (
        <div className="flex flex-col gap-2">
          {list.map((v, i) => (
            // Index keys: entries have no ids, and removing re-mounts the ones after it.
            <div key={`${i}-${list.length}`} className="flex items-start gap-1">
              <div className="min-w-0 flex-1">
                <Fixed
                  label={`${label} ${i + 1}`}
                  schema={item}
                  value={v}
                  onChange={(nv) => onChange(list.map((x, j) => (j === i ? nv : x)))}
                  sample={sample}
                />
              </div>
              <Button
                variant="ghost"
                size="icon-sm"
                aria-label={`Remove ${label} ${i + 1}`}
                onClick={() => onChange(list.filter((_, j) => j !== i))}
              >
                <Trash2 />
              </Button>
            </div>
          ))}
          <Button
            variant="outline"
            size="sm"
            className="self-start"
            onClick={() => onChange([...list, blank(item)])}
          >
            <Plus />
            Add {label.toLowerCase()}
          </Button>
        </div>
      )
    }
    case 'keyValue': {
      // ponytail: values edit as strings (they may hold {{ }}); two rows with one key merge.
      const rows = Object.entries((value ?? {}) as Params)
      const write = (r: [string, unknown][]) => onChange(Object.fromEntries(r))
      return (
        <div className="flex flex-col gap-2">
          {rows.map(([k, v], i) => (
            <div key={i} className="flex gap-1">
              <Input
                aria-label={`${label} key ${i + 1}`}
                placeholder="key"
                value={k}
                onChange={(e) => write(rows.map((r, j) => (j === i ? [e.target.value, r[1]] : r)))}
              />
              <Input
                aria-label={`${label} value ${i + 1}`}
                placeholder="value"
                value={typeof v === 'string' ? v : JSON.stringify(v)}
                onChange={(e) => write(rows.map((r, j) => (j === i ? [r[0], e.target.value] : r)))}
              />
              <Button
                variant="ghost"
                size="icon-sm"
                aria-label={`Remove ${label} ${i + 1}`}
                onClick={() => write(rows.filter((_, j) => j !== i))}
              >
                <Trash2 />
              </Button>
            </div>
          ))}
          <Button
            variant="outline"
            size="sm"
            className="self-start"
            disabled={rows.some(([k]) => k === '')}
            onClick={() => write([...rows, ['', '']])}
          >
            <Plus />
            Add {label.toLowerCase()}
          </Button>
        </div>
      )
    }
    case 'json':
      return <Json label={label} value={value} onChange={onChange} />
  }
}

/** Free JSON (strings need quotes): written back only while it parses. */
function Json({ label, value, onChange }: { label: string; value: unknown; onChange: (v: unknown) => void }) {
  const [text, setText] = useState(() => (value === undefined ? '' : JSON.stringify(value, null, 2)))
  const [bad, setBad] = useState(false)
  return (
    <div className="flex flex-col gap-1">
      <Suspense fallback={<div className="h-24 animate-pulse rounded-lg border bg-muted" />}>
        <CodeEditor
          label={label}
          language="json"
          height={96}
          value={text}
          onChange={(t) => {
            setText(t)
            if (!t.trim()) return (setBad(false), onChange(undefined))
            try {
              onChange(JSON.parse(t))
              setBad(false)
            } catch {
              setBad(true)
            }
          }}
        />
      </Suspense>
      {bad && <p className="text-xs text-destructive">Not valid JSON yet; the last valid value is kept.</p>}
    </div>
  )
}

/** Text with {{ }} highlighted (a mirror behind a transparent textarea) and the engine's result for item 0. */
function Expression(p: { label: string; value: string; onChange: (v: string) => void; sample: unknown }) {
  const preview = usePreview(p.value, p.sample)
  const box = 'col-start-1 row-start-1 px-2.5 py-1.5 font-mono text-xs break-words whitespace-pre-wrap'
  return (
    <div className="flex flex-col gap-1">
      <div className="grid rounded-lg border border-input focus-within:border-ring focus-within:ring-3 focus-within:ring-ring/50">
        <div aria-hidden className={box}>
          {segments(p.value).map((s, i) =>
            s.expr ? (
              <span key={i} className="rounded-sm bg-primary/15 text-primary">
                {s.text}
              </span>
            ) : (
              <span key={i}>{s.text}</span>
            ),
          )}
          {/* keeps a trailing newline's height */}{' '}
        </div>
        <textarea
          aria-label={`${p.label} expression`}
          spellCheck={false}
          rows={1}
          value={p.value}
          placeholder="{{ $json.field }}"
          onChange={(e) => p.onChange(e.target.value)}
          className={`${box} resize-none overflow-hidden bg-transparent text-transparent caret-foreground outline-none placeholder:text-muted-foreground`}
        />
      </div>
      <Result preview={preview.data} pending={preview.isFetching} on={p.value.includes('{{')} />
    </div>
  )
}

function Result({
  preview,
  pending,
  on,
}: {
  preview?: { value?: unknown; error?: string }
  pending: boolean
  on: boolean
}) {
  if (!on) return null
  const text =
    preview?.error ?? (typeof preview?.value === 'string' ? preview.value : JSON.stringify(preview?.value))
  return (
    <output
      aria-label="Expression result"
      className={`truncate font-mono text-xs ${preview?.error ? 'text-destructive' : 'text-muted-foreground'} ${pending ? 'opacity-60' : ''}`}
    >
      {preview ? text || '""' : '…'}
    </output>
  )
}
