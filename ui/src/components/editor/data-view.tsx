import { useVirtualizer } from '@tanstack/react-virtual'
import { useRef, useState, type ReactNode } from 'react'

import { ToggleGroup, ToggleGroupItem } from '@/components/ui/toggle-group'
import { exprFor } from '@/lib/params'

type Path = (string | number)[]
/** Where a field's expression points: `$json` (direct input) or another node's output by name. */
export type Source = { node?: string; onPick: (expr: string) => void }

const views = ['tree', 'json', 'table'] as const
type View = (typeof views)[number]

/**
 * Items as a Tree, JSON or Table, one virtual row per item (outputs can be thousands long).
 * With `source`, every field name is draggable into a parameter, or click-inserts its expression.
 */
export function DataView({ items, source, label }: { items: unknown[]; source?: Source; label: string }) {
  const [view, setView] = useState<View>('tree')
  const scroll = useRef<HTMLDivElement>(null)
  // The compiler skips this component (useVirtualizer's functions change every render); that is fine.
  // oxlint-disable-next-line react/incompatible-library
  const rows = useVirtualizer({
    count: items.length,
    getScrollElement: () => scroll.current,
    estimateSize: () => (view === 'table' ? 28 : 120),
    overscan: 8,
  })
  const columns = view === 'table' ? columnsOf(items) : []
  return (
    <div className="flex min-h-0 flex-1 flex-col gap-2">
      <ToggleGroup
        type="single"
        size="sm"
        variant="outline"
        aria-label={`${label} view`}
        value={view}
        onValueChange={(v) => v && setView(v as View)}
        className="self-start"
      >
        {views.map((v) => (
          <ToggleGroupItem key={v} value={v} className="px-2 text-xs capitalize">
            {v === 'json' ? 'JSON' : v}
          </ToggleGroupItem>
        ))}
      </ToggleGroup>
      <div ref={scroll} className="min-h-0 flex-1 overflow-auto font-mono text-xs" aria-label={label}>
        {view === 'table' && (
          <div className="sticky top-0 z-10 flex w-max border-b bg-background font-medium">
            {columns.map((c) => (
              <div key={c} className="w-36 shrink-0 truncate px-2 py-1">
                <Field path={[c]} source={source}>
                  {c}
                </Field>
              </div>
            ))}
          </div>
        )}
        <div className="relative w-full" style={{ height: rows.getTotalSize() }}>
          {rows.getVirtualItems().map((r) => {
            const item = items[r.index]
            return (
              <div
                key={r.key}
                data-index={r.index}
                ref={rows.measureElement}
                className="absolute left-0 w-full"
                style={{ transform: `translateY(${r.start}px)` }}
              >
                {view === 'table' ? (
                  <div className="flex w-max border-b">
                    {columns.map((c) => (
                      <div key={c} className="w-36 shrink-0 truncate px-2 py-1" title={short(field(item, c))}>
                        {short(field(item, c))}
                      </div>
                    ))}
                  </div>
                ) : (
                  <div className="border-b py-1.5">
                    <div className="text-[10px] text-muted-foreground">item {r.index}</div>
                    {view === 'json' ? (
                      <pre className="break-all whitespace-pre-wrap">{JSON.stringify(item, null, 2)}</pre>
                    ) : (
                      <Tree value={item} path={[]} source={source} />
                    )}
                  </div>
                )}
              </div>
            )
          })}
        </div>
      </div>
    </div>
  )
}

function Tree({ value, path, source }: { value: unknown; path: Path; source?: Source }) {
  if (value === null || typeof value !== 'object') return <Leaf value={value} />
  const entries: [string | number, unknown][] = Array.isArray(value)
    ? value.map((v, i) => [i, v])
    : Object.entries(value)
  if (!entries.length)
    return <span className="text-muted-foreground">{Array.isArray(value) ? '[]' : '{}'}</span>
  return (
    // ponytail: always expanded; collapse toggles when deep payloads make this unreadable.
    <ul className={path.length ? 'ml-3 border-l pl-2' : ''}>
      {entries.map(([k, v]) => {
        const nested = v !== null && typeof v === 'object'
        return (
          <li key={k}>
            <Field path={[...path, k]} source={source}>
              {typeof k === 'number' ? `[${k}]` : k}
            </Field>
            {nested ? (
              <Tree value={v} path={[...path, k]} source={source} />
            ) : (
              <>
                : <Leaf value={v} />
              </>
            )}
          </li>
        )
      })}
    </ul>
  )
}

/** A field name; with a source, drag it into a field (the browser drops text at the caret) or click to insert. */
function Field({ path, source, children }: { path: Path; source?: Source; children: ReactNode }) {
  if (!source) return <span className="text-primary">{children}</span>
  const expr = exprFor(path, source.node)
  return (
    <button
      type="button"
      draggable
      title={`${expr}: drag into a field, or click to insert`}
      aria-label={expr}
      onDragStart={(e) => {
        e.dataTransfer.setData('text/plain', expr)
        e.dataTransfer.effectAllowed = 'copy'
      }}
      onClick={() => source.onPick(expr)}
      className="cursor-grab rounded-sm text-primary hover:bg-primary/10 hover:underline"
    >
      {children}
    </button>
  )
}

function Leaf({ value }: { value: unknown }) {
  const color = typeof value === 'string' ? 'text-success' : value === null ? 'text-muted-foreground' : ''
  return <span className={`break-all ${color}`}>{JSON.stringify(value)}</span>
}

function columnsOf(items: unknown[]) {
  const cols = new Set<string>()
  // ponytail: keys of the first 200 items; a later item's extra keys show only in Tree/JSON.
  for (const it of items.slice(0, 200))
    if (it && typeof it === 'object') Object.keys(it).forEach((k) => cols.add(k))
  return [...cols]
}

const field = (item: unknown, k: string) =>
  item && typeof item === 'object' ? (item as Record<string, unknown>)[k] : undefined
const short = (v: unknown) => (v === undefined ? '' : typeof v === 'string' ? v : JSON.stringify(v))
