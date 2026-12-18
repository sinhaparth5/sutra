import { useQuery } from '@tanstack/react-query'
import { Link } from '@tanstack/react-router'
import { Braces, ChevronRight, Pin, PinOff, Plus, Trash2 } from 'lucide-react'
import { lazy, Suspense, useRef, useState, type ReactNode } from 'react'
import { toast } from 'sonner'

import { CredentialDialog } from '@/components/credential-dialog'
import { AgentTrace } from '@/components/editor/agent-trace'
import { DataView } from '@/components/editor/data-view'
import { Badge } from '@/components/ui/badge'

import { Button } from '@/components/ui/button'
import { Dialog, DialogContent, DialogDescription, DialogTitle } from '@/components/ui/dialog'
import { Input } from '@/components/ui/input'
import { Switch } from '@/components/ui/switch'
import { Tabs, TabsContent, TabsList, TabsTrigger } from '@/components/ui/tabs'
import { Textarea } from '@/components/ui/textarea'
import { api, type NodeRun, type NodeType, type PinnedItems } from '@/lib/api'
import { labelOf, type DefNode } from '@/lib/graph'
import { blank, isExpr, itemsOf, kindOf, labelize, segments, setKey, toExpr, type Schema } from '@/lib/params'
import {
  useCredentials,
  useDataTables,
  useLastRun,
  useMcpTools,
  usePins,
  usePreview,
  useSetPin,
  useWorkflows,
} from '@/lib/queries'

const CodeEditor = lazy(() => import('./code-editor'))

type Params = Record<string, unknown>
export type Upstream = { id: string; name: string; direct: boolean }
type TextField = HTMLInputElement | HTMLTextAreaElement

/** Double-clicked node's drawer: upstream data | parameters & settings | this node's output. */
export function Inspector(props: {
  workflowId: string
  node: DefNode
  type: NodeType | undefined
  /** Nodes feeding this one, nearest first. */
  upstream: Upstream[]
  onChange: (n: DefNode) => void
  onClose: () => void
}) {
  const { node, onChange, workflowId } = props
  const run = useLastRun(workflowId, node.id)
  const pins = usePins(workflowId).data ?? {}
  const [from, setFrom] = useState(props.upstream[0]?.id)
  const up = props.upstream.find((u) => u.id === from)
  const upRun = useLastRun(workflowId, up?.id)
  // ponytail: every port of the upstream node; filter by the connecting edge's port if If/Switch
  // branches make this confusing.
  const upItems = up && (pins[up.id] ?? upRun.data?.output)?.map((i) => i.json)
  const sample = run.data?.input[0]?.json ?? upItems?.[0] ?? {}

  // The last focused text parameter: clicking a field name in the input pane inserts there.
  const last = useRef<TextField>(null)
  const pick = (expr: string) => {
    const el = last.current
    if (!el?.isConnected) {
      void navigator.clipboard?.writeText(expr).catch(() => {})
      toast(`Copied ${expr}. Click into a parameter first to insert it there.`)
      return
    }
    el.focus()
    el.setRangeText(expr, el.selectionStart ?? el.value.length, el.selectionEnd ?? el.value.length, 'end')
    // setRangeText skips React's value tracker, so this input event reaches onChange.
    el.dispatchEvent(new Event('input', { bubbles: true }))
  }
  const schema = (props.type?.parameters ?? {}) as Schema
  const params = node.parameters ?? {}
  const setParam = (k: string, v: unknown) => onChange({ ...node, parameters: setKey(params, k, v) })

  // Narrow screens: one pane at a time, by tab. md and up: all three side by side.
  const pane =
    'flex min-h-0 flex-col overflow-auto p-1 data-[state=inactive]:hidden md:data-[state=inactive]:flex'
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
              <h3 className="font-medium">Input</h3>
              {props.upstream.length > 1 && (
                <Select
                  label="Input from"
                  value={from ?? ''}
                  options={props.upstream.map((u) => u.id)}
                  names={Object.fromEntries(props.upstream.map((u) => [u.id, u.name]))}
                  onChange={(v) => v && setFrom(v)}
                />
              )}
              {!up ? (
                <p className="text-xs text-muted-foreground">
                  Nothing feeds this node: connect one to see its data.
                </p>
              ) : upItems ? (
                <>
                  <p className="text-xs text-muted-foreground">
                    {up.name} · {upItems.length} items{pins[up.id] && ' · pinned'}
                  </p>
                  <DataView
                    label="Input data"
                    items={upItems}
                    source={{ node: up.direct ? undefined : up.name, onPick: pick }}
                  />
                </>
              ) : (
                <p className="text-xs text-muted-foreground">
                  Test-run the workflow, or pin data on {up.name}, to see its output here.
                </p>
              )}
            </TabsContent>
            <TabsContent
              value="parameters"
              forceMount
              className={`${pane} min-w-0 flex-1`}
              onFocusCapture={(e) => {
                const t = e.target
                const text =
                  t instanceof HTMLTextAreaElement || (t instanceof HTMLInputElement && t.type === 'text')
                if (text && !t.closest('.monaco-editor')) last.current = t
              }}
            >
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
                      siblings={params}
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
              <Output
                workflowId={workflowId}
                nodeId={node.id}
                run={run.data ?? undefined}
                pinned={pins[node.id]}
              />
            </TabsContent>
          </div>
        </Tabs>
      </DialogContent>
    </Dialog>
  )
}

/** One node of a past execution, read-only: what came in, what went out. */
export function RunPanel(props: {
  workflowId: string
  executionId: string
  node: DefNode
  onClose: () => void
}) {
  const run = useQuery({
    queryKey: ['executions', props.executionId, 'node', props.node.id],
    queryFn: () => api.nodeRun(props.executionId, props.node.id),
    retry: false,
  })
  return (
    <Dialog open onOpenChange={(o) => !o && props.onClose()}>
      <DialogContent className="flex h-[80svh] flex-col gap-3 p-3 sm:max-w-[min(96vw,1100px)]">
        <DialogTitle>{props.node.name}</DialogTitle>
        <DialogDescription className="text-xs">{labelOf(props.node.type)}</DialogDescription>
        {run.isError ? (
          <p className="text-sm text-muted-foreground">This run did not reach this node.</p>
        ) : (
          <div className="grid min-h-0 flex-1 gap-3 md:grid-cols-2">
            <section className="flex min-h-0 flex-col gap-2 overflow-auto">
              <h3 className="font-medium">Input</h3>
              <DataView label="Input data" items={run.data?.input.map((i) => i.json) ?? []} />
            </section>
            <section className="flex min-h-0 flex-col gap-2 overflow-auto">
              <Output workflowId={props.workflowId} nodeId={props.node.id} run={run.data} readOnly />
            </section>
          </div>
        )}
      </DialogContent>
    </Dialog>
  )
}

/** The last run's output per port, or the pinned items that replace it; pin, edit or unpin. */
function Output(props: {
  workflowId: string
  nodeId: string
  run?: NodeRun
  pinned?: PinnedItems
  readOnly?: boolean
}) {
  const { run, pinned } = props
  const setPin = useSetPin(props.workflowId)
  const [editing, setEditing] = useState(false)
  const out = run?.output ?? []
  const ports = [...new Set(out.map((i) => i.port ?? 'main'))]
  const [port, setPort] = useState<string>()
  const shown = port && ports.includes(port) ? port : ports[0]
  const items = pinned
    ? pinned.map((i) => i.json)
    : out.filter((i) => (i.port ?? 'main') === shown).map((i) => i.json)
  const save = (next: PinnedItems | null) =>
    setPin.mutate({ nodeId: props.nodeId, items: next }, { onSuccess: () => setEditing(false) })
  return (
    <>
      <div className="flex flex-wrap items-center gap-2">
        <h3 className="font-medium">Output</h3>
        {pinned && (
          <Badge variant="secondary">
            <Pin /> Pinned
          </Badge>
        )}
        <div className="ml-auto flex gap-1" hidden={props.readOnly}>
          {pinned ? (
            <Button variant="ghost" size="xs" disabled={setPin.isPending} onClick={() => save(null)}>
              <PinOff /> Unpin
            </Button>
          ) : (
            <Button
              variant="ghost"
              size="xs"
              disabled={!items.length || setPin.isPending}
              title="Manual runs use these items instead of running the node"
              onClick={() => save(items.map((json) => ({ json: json as Record<string, unknown> })))}
            >
              <Pin /> Pin
            </Button>
          )}
          <Button variant="ghost" size="xs" onClick={() => setEditing(!editing)}>
            {editing ? 'Cancel' : pinned ? 'Edit' : 'Set data'}
          </Button>
        </div>
      </div>
      {editing ? (
        <PinEditor items={items} pending={setPin.isPending} onSave={save} />
      ) : (
        <>
          {run && !pinned && (
            <p className="text-xs text-muted-foreground">
              {run.status.toLowerCase()} · {run.itemCount} items · {run.durationMs} ms
            </p>
          )}
          {!pinned && ports.length > 1 && (
            <div className="flex flex-wrap gap-1" role="group" aria-label="Output port">
              {ports.map((p) => (
                <Button
                  key={p}
                  size="xs"
                  variant={p === shown ? 'secondary' : 'ghost'}
                  aria-pressed={p === shown}
                  onClick={() => setPort(p)}
                >
                  {p} · {out.filter((i) => (i.port ?? 'main') === p).length}
                </Button>
              ))}
            </div>
          )}
          {run?.error && !pinned && (
            <pre className="rounded-md border border-destructive/40 bg-destructive/10 p-2 text-xs break-all whitespace-pre-wrap text-destructive">
              {run.error}
            </pre>
          )}
          {run?.logs && !pinned && (
            <details>
              <summary className="cursor-pointer text-xs font-medium">Console</summary>
              <pre aria-label="Console" className="max-h-40 overflow-auto rounded-md bg-muted p-2 text-xs">
                {run.logs}
              </pre>
            </details>
          )}
          {run && !pinned && <AgentTrace items={items} />}
          {pinned || run ? (
            <DataView label="Output data" items={items} />
          ) : (
            <p className="text-xs text-muted-foreground">Test-run the workflow to see this node's output.</p>
          )}
        </>
      )}
    </>
  )
}

/** Pinned data as JSON: an array of objects (or one object), each becoming an item's json. */
function PinEditor(props: { items: unknown[]; pending: boolean; onSave: (items: PinnedItems) => void }) {
  const [text, setText] = useState(() => JSON.stringify(props.items, null, 2))
  const [error, setError] = useState('')
  const save = () => {
    try {
      const v: unknown = JSON.parse(text)
      const list = Array.isArray(v) ? v : [v]
      if (!list.every((x) => x && typeof x === 'object' && !Array.isArray(x)))
        return setError('Each item must be a JSON object.')
      props.onSave(list.map((json) => ({ json: json as Record<string, unknown> })))
    } catch (e) {
      setError(e instanceof Error ? e.message : 'Not valid JSON')
    }
  }
  return (
    <div className="flex min-h-0 flex-1 flex-col gap-2">
      <Suspense fallback={<div className="h-64 animate-pulse rounded-lg border bg-muted" />}>
        <CodeEditor label="Pinned data" language="json" height={260} value={text} onChange={setText} />
      </Suspense>
      {error && <p className="text-xs text-destructive">{error}</p>}
      <Button size="sm" className="self-start" disabled={props.pending} onClick={save}>
        <Pin /> Save pinned data
      </Button>
    </div>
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
  names?: Record<string, string>
}) {
  return (
    <select
      aria-label={props.label}
      value={props.value}
      onChange={(e) => props.onChange(e.target.value || undefined)}
      className="h-8 rounded-lg border border-input bg-transparent px-2 text-sm transition-colors outline-none focus-visible:border-ring focus-visible:ring-3 focus-visible:ring-ring/50 dark:bg-input/30"
    >
      <option value="">—</option>
      {props.options.map((o) => (
        <option key={String(o)} value={String(o)}>
          {props.names?.[String(o)] ?? String(o)}
        </option>
      ))}
    </select>
  )
}

/** A stored workflow by name; the value is its id. */
export function WorkflowPicker(props: {
  value: string
  onChange: (id: string | undefined) => void
  label?: string
}) {
  const items = useWorkflows().data?.items ?? []
  return (
    <Select
      label={props.label}
      value={props.value}
      options={items.map((w) => w.id)}
      names={Object.fromEntries(items.map((w) => [w.id, w.name]))}
      onChange={props.onChange}
    />
  )
}

/** Credentials of `type` by name, or "Create new…" which opens the dialog with the type fixed. */
function CredentialPicker(props: {
  label: string
  type: string
  value: string
  onChange: (id: string | undefined) => void
}) {
  const all = useCredentials().data ?? []
  const [creating, setCreating] = useState(false)
  const types = props.type.split('|') // "smtp|oauth2": any of these
  const mine = all.filter((c) => types.includes(c.type))
  const NEW = '\0new'
  return (
    <>
      <Select
        label={props.label}
        value={props.value}
        options={[...mine.map((c) => c.id), NEW]}
        names={{
          ...Object.fromEntries(mine.map((c) => [c.id, c.name])),
          [NEW]: `Create new ${types[0]}…`,
        }}
        onChange={(v) => (v === NEW ? setCreating(true) : props.onChange(v))}
      />
      {props.value && !all.some((c) => c.id === props.value) && (
        <p className="text-xs text-destructive">This credential no longer exists.</p>
      )}
      <CredentialDialog
        open={creating}
        type={types[0]}
        onOpenChange={setCreating}
        onSaved={(c) => props.onChange(c.id)}
      />
    </>
  )
}

type FieldProps = {
  label: string
  schema: Schema
  value: unknown
  onChange: (v: unknown) => void
  sample: unknown
  required?: boolean
  siblings?: Params // the node's other parameters, for pickers that depend on one
}

/** One parameter: its Fixed control, or (toggle) an expression resolved per item. */
function Field(p: FieldProps) {
  const kind = kindOf(p.schema)
  // Code is JavaScript already; its {{ }} is not an expression.
  const [chosen, setChosen] = useState(false)
  const tables = useDataTables(p.schema.format === 'dataTable' || p.schema.format === 'dataTableColumn')
  // MCP node: the tools of the server its credential names (a fixed one).
  const server = p.siblings?.credential
  const mcp = useMcpTools(
    p.schema.format?.startsWith('mcp') && typeof server === 'string' && !isExpr(server) ? server : undefined,
  )
  const tool = mcp.data?.tools.find((t) => t.name === p.siblings?.tool)
  // A {{ }} dropped or inserted into a fixed text field turns it into an expression.
  const expr = kind !== 'code' && (chosen || isExpr(p.value))
  const setExpr = setChosen
  const label = `${p.label}${p.required ? ' *' : ''}`
  if (p.schema.format === 'workflow' && !isExpr(p.value))
    return (
      <Row label={label}>
        <WorkflowPicker
          label={p.label}
          value={typeof p.value === 'string' ? p.value : ''}
          onChange={p.onChange}
        />
      </Row>
    )
  const ofTable = (ref: unknown) => tables.data?.find((t) => t.id === ref || t.name === ref)
  if (p.schema.format === 'dataTable' && !isExpr(p.value)) {
    const all = tables.data ?? []
    return (
      <Row label={label}>
        <Select
          label={p.label}
          value={ofTable(p.value)?.id ?? ''}
          options={all.map((t) => t.id)}
          names={Object.fromEntries(all.map((t) => [t.id, t.name]))}
          onChange={p.onChange}
        />
        {!all.length && tables.isSuccess && (
          <p className="text-xs text-muted-foreground">
            No data tables yet: create one on the{' '}
            <Link to="/tables" className="underline">
              Data tables
            </Link>{' '}
            page.
          </p>
        )}
      </Row>
    )
  }
  // Columns of the table the node picked, when it is a fixed one.
  const columns = ofTable(p.siblings?.table)?.columns
  if (p.schema.format === 'dataTableColumn' && columns && !isExpr(p.value))
    return (
      <Row label={label}>
        <Select
          label={p.label}
          value={typeof p.value === 'string' ? p.value : ''}
          options={columns.map((c) => c.name)}
          onChange={p.onChange}
        />
      </Row>
    )
  if (p.schema.format === 'mcpTool' && !isExpr(p.value) && (mcp.data || mcp.error))
    return (
      <Row label={label}>
        {mcp.data ? (
          <Select
            label={p.label}
            value={typeof p.value === 'string' ? p.value : ''}
            options={mcp.data.tools.map((t) => t.name)}
            onChange={p.onChange}
          />
        ) : (
          <Fixed {...p} />
        )}
        {mcp.error && <p className="text-xs text-destructive">Could not list tools: {mcp.error.message}</p>}
        {tool?.description && <p className="text-xs text-muted-foreground">{tool.description}</p>}
      </Row>
    )
  // The arguments as a form from the tool's input schema, when it describes its fields.
  const args = tool?.inputSchema as Schema | undefined
  if (
    p.schema.format === 'mcpArguments' &&
    args?.properties &&
    Object.keys(args.properties).length &&
    !isExpr(p.value)
  )
    return (
      <Row label={label}>
        <div className="flex flex-col gap-3 rounded-lg border p-3">
          <GroupFields schema={args} value={p.value} onChange={p.onChange} sample={p.sample} />
        </div>
      </Row>
    )
  if (p.schema.credentialType)
    return (
      <Row label={label}>
        <CredentialPicker
          label={p.label}
          type={p.schema.credentialType}
          value={typeof p.value === 'string' ? p.value : ''}
          onChange={p.onChange}
        />
      </Row>
    )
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
    case 'group':
      return (
        <div className="flex flex-col gap-3 rounded-lg border p-3">
          <GroupFields schema={schema} value={value} onChange={onChange} sample={sample} />
        </div>
      )
    case 'list': {
      const list = Array.isArray(value) ? value : []
      const item = itemsOf(schema)
      return (
        <div className="flex flex-col gap-2">
          {list.map((v, i) =>
            // Index keys: entries have no ids, and removing re-mounts the ones after it.
            kindOf(item) === 'group' ? (
              <Entry
                key={`${i}-${list.length}`}
                schema={item}
                value={v}
                removeLabel={`Remove ${label} ${i + 1}`}
                onRemove={() => onChange(list.filter((_, j) => j !== i))}
              >
                <GroupFields
                  schema={item}
                  value={v}
                  onChange={(nv) => onChange(list.map((x, j) => (j === i ? nv : x)))}
                  sample={sample}
                />
              </Entry>
            ) : (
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
            ),
          )}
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

function GroupFields({ schema, value, onChange, sample }: Omit<FieldProps, 'label'>) {
  const obj = (value ?? {}) as Params
  return Object.entries(schema.properties!).map(([k, s]) => (
    <Field
      key={k}
      label={labelize(k)}
      required={schema.required?.includes(k)}
      schema={s}
      value={obj[k]}
      onChange={(v) => onChange(setKey(obj, k, v))}
      sample={sample}
    />
  ))
}

const brief = (v: unknown) => (typeof v === 'string' ? v : JSON.stringify(v))

/** A list entry as one summary line ("total · number · 5"); click to edit. New (empty) ones start open. */
function Entry(props: {
  schema: Schema
  value: unknown
  removeLabel: string
  onRemove: () => void
  children: ReactNode
}) {
  const obj = (props.value ?? {}) as Params
  const [open, setOpen] = useState(() => Object.keys(obj).length === 0)
  const parts = Object.keys(props.schema.properties!)
    .map((k) => obj[k])
    .filter((v) => v !== undefined && v !== '')
  return (
    <div className="rounded-lg border">
      <div className="flex items-center gap-1 pr-1">
        <button
          type="button"
          aria-expanded={open}
          title={parts.map(brief).join(' · ')}
          onClick={() => setOpen(!open)}
          className="flex h-8 min-w-0 flex-1 items-center gap-1.5 rounded-lg px-2 text-left text-sm outline-none hover:bg-muted/60 focus-visible:ring-3 focus-visible:ring-ring/50"
        >
          <ChevronRight className={`size-4 shrink-0 transition-transform ${open ? 'rotate-90' : ''}`} />
          {parts.length ? (
            <span className="truncate">
              <span className="font-medium">{brief(parts[0])}</span>
              {parts.slice(1).map((p, i) => (
                <span key={i} className="text-muted-foreground">
                  {' '}
                  · {brief(p)}
                </span>
              ))}
            </span>
          ) : (
            <span className="text-muted-foreground italic">Not set</span>
          )}
        </button>
        <Button variant="ghost" size="icon-sm" aria-label={props.removeLabel} onClick={props.onRemove}>
          <Trash2 />
        </Button>
      </div>
      {open && <div className="flex flex-col gap-3 border-t p-3">{props.children}</div>}
    </div>
  )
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
