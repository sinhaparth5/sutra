import { createFileRoute, Link, useNavigate } from '@tanstack/react-router'
import { RotateCcw, Trash2 } from 'lucide-react'
import { useEffect, useRef, useState } from 'react'

import { Page } from '@/components/page'
import { StatusBadge, type ExecutionStatus as BadgeStatus } from '@/components/status-badge'
import { Button } from '@/components/ui/button'
import { Input } from '@/components/ui/input'
import { Table, TableBody, TableCell, TableHead, TableHeader, TableRow } from '@/components/ui/table'
import { api, type Execution } from '@/lib/api'
import { toFilter, type Search } from '@/lib/executions'
import { duration, relative } from '@/lib/format'
import {
  executionsQuery,
  useBulkExecutions,
  useExecutions,
  useWorkflows,
  workflowsQuery,
} from '@/lib/queries'
import { useNow } from '@/lib/use-now'

import progress from '@/assets/illustrations/iso-runs.svg?raw'
import voidArt from '@/assets/illustrations/iso-empty.svg?raw'
import { EmptyState } from '@/components/illustration'

const STATUSES = ['QUEUED', 'RUNNING', 'SUCCESS', 'FAILED', 'CANCELED', 'INTERRUPTED'] as const
const MODES = ['manual', 'test', 'webhook', 'cron', 'subworkflow', 'error', 'cli'] as const
const RETRYABLE = new Set<Execution['status']>(['FAILED', 'CANCELED', 'INTERRUPTED'])

const pick = <T extends string>(v: unknown, of: readonly T[]) => (of.includes(v as T) ? (v as T) : undefined)
const day = (v: unknown) => (typeof v === 'string' && /^\d{4}-\d{2}-\d{2}$/.test(v) ? v : undefined)

export const Route = createFileRoute('/executions/')({
  validateSearch: (s: Record<string, unknown>): Search =>
    Object.fromEntries(
      Object.entries({
        workflowId: typeof s.workflowId === 'string' ? s.workflowId : undefined,
        status: pick(s.status, STATUSES),
        mode: pick(s.mode, MODES),
        from: day(s.from),
        to: day(s.to),
      }).filter(([, v]) => v),
    ),
  loaderDeps: ({ search }) => search,
  loader: ({ context: { queryClient: qc }, deps }) =>
    Promise.all([
      qc.ensureInfiniteQueryData(executionsQuery(toFilter(deps))),
      qc.ensureQueryData(workflowsQuery()),
    ]),
  head: () => ({ meta: [{ title: 'Executions · sutra' }] }),
  component: ExecutionsPage,
})

const select =
  'h-8 rounded-lg border border-input bg-background px-2 text-sm text-foreground outline-none focus-visible:ring-[3px] focus-visible:ring-ring/50'

function ExecutionsPage() {
  const search = Route.useSearch()
  const navigate = useNavigate({ from: Route.fullPath })
  const now = useNow()
  const { data, hasNextPage, isFetchingNextPage, fetchNextPage, isFetching } = useExecutions(toFilter(search))
  const workflows = useWorkflows().data?.items ?? []
  const names = new Map(workflows.map((w) => [w.id, w.name]))
  const [selected, setSelected] = useState<Set<string>>(new Set())
  const del = useBulkExecutions('delete', api.deleteExecution)
  const retry = useBulkExecutions('retry', api.retryExecution)

  const rows = data?.pages.flatMap((p) => p.items) ?? []
  const picked = rows.filter((r) => selected.has(r.id))
  const retryable = picked.filter((r) => RETRYABLE.has(r.status) && r.workflowId)
  const set = (patch: Partial<Search>) =>
    void navigate({ search: (s) => ({ ...s, ...patch }), replace: true }).then(() => setSelected(new Set()))
  const toggle = (id: string) =>
    setSelected((s) => {
      const n = new Set(s)
      if (!n.delete(id)) n.add(id)
      return n
    })

  // Infinite scroll: the row after the last one loads the next page when it scrolls into view.
  const sentinel = useRef<HTMLTableRowElement>(null)
  useEffect(() => {
    const el = sentinel.current
    if (!el || !hasNextPage) return
    const io = new IntersectionObserver(
      ([e]) => e?.isIntersecting && !isFetchingNextPage && void fetchNextPage(),
    )
    io.observe(el)
    return () => io.disconnect()
  }, [hasNextPage, isFetchingNextPage, fetchNextPage])

  return (
    <Page title="Executions" description="Every run, newest first.">
      <div className="flex flex-wrap items-center gap-2">
        <div className="flex flex-wrap gap-1" role="group" aria-label="Status">
          {STATUSES.map((st) => (
            <button
              key={st}
              aria-pressed={search.status === st}
              onClick={() => set({ status: search.status === st ? undefined : st })}
              className={`rounded-md outline-none focus-visible:ring-[3px] focus-visible:ring-ring/50 ${
                search.status && search.status !== st ? 'opacity-40 hover:opacity-100' : ''
              }`}
            >
              <StatusBadge status={st.toLowerCase() as BadgeStatus} />
            </button>
          ))}
        </div>
        <select
          aria-label="Workflow"
          className={select}
          value={search.workflowId ?? ''}
          onChange={(e) => set({ workflowId: e.target.value || undefined })}
        >
          <option value="">Any workflow</option>
          {workflows.map((w) => (
            <option key={w.id} value={w.id}>
              {w.name}
            </option>
          ))}
        </select>
        <select
          aria-label="Mode"
          className={select}
          value={search.mode ?? ''}
          onChange={(e) => set({ mode: pick(e.target.value, MODES) })}
        >
          <option value="">Any mode</option>
          {MODES.map((m) => (
            <option key={m} value={m}>
              {m}
            </option>
          ))}
        </select>
        <Input
          type="date"
          aria-label="From"
          className="h-8 w-36"
          value={search.from ?? ''}
          onChange={(e) => set({ from: day(e.target.value) })}
        />
        <span className="text-muted-foreground">–</span>
        <Input
          type="date"
          aria-label="To"
          className="h-8 w-36"
          value={search.to ?? ''}
          onChange={(e) => set({ to: day(e.target.value) })}
        />
        {!!picked.length && (
          <div className="ml-auto flex items-center gap-2">
            <span className="text-sm text-muted-foreground">{picked.length} selected</span>
            <Button
              variant="outline"
              size="sm"
              disabled={!retryable.length || retry.isPending}
              onClick={() =>
                retry.mutate(
                  retryable.map((r) => r.id),
                  { onSuccess: () => setSelected(new Set()) },
                )
              }
            >
              <RotateCcw /> Retry failed ({retryable.length})
            </Button>
            <Button
              variant="destructive"
              size="sm"
              disabled={del.isPending}
              onClick={() =>
                del.mutate(
                  picked.map((r) => r.id),
                  { onSuccess: () => setSelected(new Set()) },
                )
              }
            >
              <Trash2 /> Delete
            </Button>
          </div>
        )}
      </div>

      <section className="rounded-3xl bg-card ring-1 ring-foreground/5" aria-busy={isFetching}>
        <Table>
          <TableHeader>
            <TableRow>
              <TableHead className="w-8 pl-4">
                <input
                  type="checkbox"
                  aria-label="Select all"
                  checked={!!rows.length && picked.length === rows.length}
                  onChange={(e) => setSelected(new Set(e.target.checked ? rows.map((r) => r.id) : []))}
                />
              </TableHead>
              <TableHead>ID</TableHead>
              <TableHead>Workflow</TableHead>
              <TableHead>Mode</TableHead>
              <TableHead>Status</TableHead>
              <TableHead>Started</TableHead>
              <TableHead className="pr-4 text-right">Duration</TableHead>
            </TableRow>
          </TableHeader>
          <TableBody>
            {rows.map((e) => (
              <TableRow key={e.id} data-state={selected.has(e.id) ? 'selected' : undefined}>
                <TableCell className="pl-4">
                  <input
                    type="checkbox"
                    aria-label={`Select ${e.id}`}
                    checked={selected.has(e.id)}
                    onChange={() => toggle(e.id)}
                  />
                </TableCell>
                <TableCell className="font-mono text-xs">
                  {/* UUIDv7: the head is the timestamp, so the tail is what tells rows apart. */}
                  <Link
                    to="/executions/$executionId"
                    params={{ executionId: e.id }}
                    className="hover:underline"
                    title={e.id}
                  >
                    {e.id.slice(-8)}
                  </Link>
                </TableCell>
                <TableCell>
                  {e.workflowId ? (
                    <>
                      {names.get(e.workflowId) ?? e.workflowId}
                      {e.workflowVersion && (
                        <span className="ml-1.5 font-mono text-xs text-muted-foreground">
                          v{e.workflowVersion}
                        </span>
                      )}
                    </>
                  ) : (
                    <span className="text-muted-foreground">CLI run</span>
                  )}
                </TableCell>
                <TableCell className="text-muted-foreground">{e.mode}</TableCell>
                <TableCell>
                  <StatusBadge status={e.status.toLowerCase() as BadgeStatus} />
                </TableCell>
                <TableCell className="text-muted-foreground" title={e.startedAt}>
                  {relative(e.startedAt, now)}
                </TableCell>
                <TableCell className="pr-4 text-right font-mono text-xs">{duration(e)}</TableCell>
              </TableRow>
            ))}
            {!rows.length && (
              <TableRow>
                <TableCell colSpan={7} className="p-0">
                  {Object.values(search).some(Boolean) ? (
                    <EmptyState
                      svg={voidArt}
                      title="No executions match these filters"
                      className="border-0 bg-transparent"
                    >
                      Widen the date range or clear a filter.
                    </EmptyState>
                  ) : (
                    <EmptyState
                      svg={progress}
                      title="Nothing has run yet"
                      className="border-0 bg-transparent"
                    >
                      Every run, from a webhook, a schedule or the editor's Run button, is recorded here with
                      its input and output per node.
                    </EmptyState>
                  )}
                </TableCell>
              </TableRow>
            )}
            {hasNextPage && (
              <TableRow ref={sentinel}>
                <TableCell colSpan={7} className="py-4 text-center text-xs text-muted-foreground">
                  Loading more…
                </TableCell>
              </TableRow>
            )}
          </TableBody>
        </Table>
      </section>
    </Page>
  )
}
