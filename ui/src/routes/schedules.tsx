import { createFileRoute, Link, useNavigate } from '@tanstack/react-router'
import { useEffect, useRef } from 'react'
import { AlertTriangle, CheckCircle2, ChevronLeft, ChevronRight, Plus } from 'lucide-react'

import { Page } from '@/components/page'
import { BlockView, Row } from '@/components/schedule-grid'
import { styles, type ExecutionStatus as BadgeStatus } from '@/lib/status'
import { Button } from '@/components/ui/button'
import { ToggleGroup, ToggleGroupItem } from '@/components/ui/toggle-group'
import { newNode } from '@/lib/graph'
import { schedulesQuery, useCreateWorkflow, useSchedules } from '@/lib/queries'
import {
  NAME_COL,
  blocks,
  clock,
  describe,
  failedLastHour,
  localDay,
  range,
  shift,
  type View,
} from '@/lib/schedules'
import { useNow } from '@/lib/use-now'
import { cn } from '@/lib/utils'

import scheduleArt from '@/assets/illustrations/iso-calendar.svg?raw'
import { EmptyState } from '@/components/illustration'

type Search = { day?: string; view?: View; workflowId?: string }

export const Route = createFileRoute('/schedules')({
  validateSearch: (s: Record<string, unknown>): Search =>
    Object.fromEntries(
      Object.entries({
        day: typeof s.day === 'string' && /^\d{4}-\d{2}-\d{2}$/.test(s.day) ? s.day : undefined,
        view: s.view === 'week' ? 'week' : undefined,
        workflowId: typeof s.workflowId === 'string' ? s.workflowId : undefined,
      }).filter(([, v]) => v),
    ),
  loaderDeps: ({ search: { day, view } }) => ({ day, view }),
  loader: ({ context, deps }) => {
    const { from, to } = range(deps.day ?? localDay(new Date()), deps.view ?? 'day')
    return context.queryClient.ensureQueryData(schedulesQuery(from, to))
  },
  head: () => ({ meta: [{ title: 'Schedules · sutra' }] }),
  component: SchedulesPage,
})

const LEGEND: BadgeStatus[] = ['queued', 'running', 'success', 'failed', 'missed']
const select =
  'h-8 rounded-lg border border-input bg-background px-2 text-sm text-foreground outline-none focus-visible:ring-[3px] focus-visible:ring-ring/50'

function SchedulesPage() {
  const search = Route.useSearch()
  const navigate = useNavigate({ from: Route.fullPath })
  const now = useNow()
  const scroller = useRef<HTMLDivElement>(null)
  const today = localDay(new Date(now))
  const day = search.day ?? today
  const view = search.view ?? 'day'
  const { from, to } = range(day, view)
  const [t0, t1] = [Date.parse(from), Date.parse(to)]
  const all = useSchedules(from, to).data?.items ?? []
  const rows = search.workflowId ? all.filter((i) => i.workflowId === search.workflowId) : all
  const create = useCreateWorkflow()

  const go = (s: Partial<Search>) => void navigate({ search: (p) => ({ ...p, ...s }), replace: true })
  const pct = (t: number) => ((Math.min(Math.max(t, t0), t1) - t0) / (t1 - t0)) * 100
  const ticks =
    view === 'day'
      ? Array.from({ length: 24 }, (_, h) => t0 + h * 3_600_000)
      : Array.from({ length: 7 }, (_, d) => Date.parse(range(shift(day, d), 'day').from))
  const tickLabel = (t: number) =>
    view === 'day'
      ? new Date(t).toLocaleTimeString([], { hour: 'numeric' })
      : new Date(t).toLocaleDateString([], { weekday: 'short', day: 'numeric' })
  const runCount = rows.reduce((n, i) => n + i.runs.length, 0)
  const failed = failedLastHour(rows, now)
  const title = new Date(t0).toLocaleDateString([], { weekday: 'long', month: 'short', day: 'numeric' })
  const showNow = now >= t0 && now < t1
  // Open scrolled so the now-line sits a quarter in, like the design's 7 AM start; not on every tick.
  useEffect(() => {
    const el = scroller.current
    if (!el || !showNow) return
    const at = (Date.now() - t0) / (t1 - t0)
    el.scrollLeft = at * (el.scrollWidth - NAME_COL) - (el.clientWidth - NAME_COL) / 4
  }, [showNow, t0, t1])
  // An upcoming/missed fire is drawn ~10 min wide in a day, ~1 h in a week.
  const slot = (t1 - t0) / 144

  return (
    <Page
      title="Schedules"
      description={`${view === 'week' ? `Week of ${title}` : title} · ${runCount} runs · ${all.length} active schedules`}
      actions={
        <>
          <div className="flex items-center gap-1">
            <Button
              variant="outline"
              size="icon-sm"
              aria-label="Previous"
              onClick={() => go({ day: shift(day, view === 'week' ? -7 : -1) })}
            >
              <ChevronLeft />
            </Button>
            <Button
              variant="outline"
              size="sm"
              onClick={() => go({ day: undefined })}
              disabled={day === today}
            >
              Today
            </Button>
            <Button
              variant="outline"
              size="icon-sm"
              aria-label="Next"
              onClick={() => go({ day: shift(day, view === 'week' ? 7 : 1) })}
            >
              <ChevronRight />
            </Button>
          </div>
          <ToggleGroup
            type="single"
            variant="outline"
            size="sm"
            spacing={0}
            value={view}
            onValueChange={(v) => v && go({ view: v === 'week' ? 'week' : undefined })}
          >
            <ToggleGroupItem value="day">Day</ToggleGroupItem>
            <ToggleGroupItem value="week">Week</ToggleGroupItem>
          </ToggleGroup>
          <select
            aria-label="Workflow"
            className={select}
            value={search.workflowId ?? ''}
            onChange={(e) => go({ workflowId: e.target.value || undefined })}
          >
            <option value="">All schedules</option>
            {all.map((i) => (
              <option key={i.workflowId} value={i.workflowId}>
                {i.name}
              </option>
            ))}
          </select>
          <Button
            size="sm"
            disabled={create.isPending}
            onClick={() =>
              create.mutate(
                {
                  version: 1,
                  name: 'Untitled schedule',
                  nodes: [
                    { ...newNode('scheduleTrigger', [], { x: 0, y: 0 }).data.def, position: { x: 0, y: 0 } },
                  ],
                  edges: [],
                },
                {
                  onSuccess: (w) =>
                    void navigate({ to: '/workflows/$workflowId', params: { workflowId: w.id } }),
                },
              )
            }
          >
            <Plus /> New schedule
          </Button>
        </>
      }
    >
      {!all.length && (
        <EmptyState svg={scheduleArt} title="No active schedules">
          Add a Schedule trigger to a workflow and switch it on. Its runs, past and upcoming, line up here by
          hour.
        </EmptyState>
      )}
      <div
        className={cn(
          'overflow-hidden rounded-3xl border bg-card [contain:inline-size]',
          !all.length && 'hidden',
        )}
      >
        <div className="flex flex-wrap items-center justify-between gap-2 px-3 py-2">
          <span className="label-mono">
            {new Date(t0).toLocaleDateString([], { weekday: 'short', month: 'short', day: 'numeric' })} · by
            workflow
          </span>
          <ul className="flex flex-wrap gap-3" aria-label="Legend">
            {LEGEND.map((s) => (
              <li key={s} className="label-mono flex items-center gap-1.5">
                <span className={cn('size-2.5 rounded-[3px] border', styles[s])} />
                {s}
              </li>
            ))}
          </ul>
        </div>
        <div ref={scroller} className="overflow-x-auto border-y bg-card">
          <div className="relative" style={{ minWidth: NAME_COL + (view === 'day' ? 24 * 64 : 7 * 140) }}>
            {/* hour/day gridlines and the now-line, over every row */}
            <div className="pointer-events-none absolute inset-y-0 right-0" style={{ left: NAME_COL }}>
              {ticks.map((t) => (
                <div
                  key={t}
                  className="absolute inset-y-0 border-l border-dashed"
                  style={{ left: `${pct(t)}%` }}
                />
              ))}
              {showNow && (
                <div className="absolute inset-y-0 z-20 w-px bg-foreground" style={{ left: `${pct(now)}%` }}>
                  <span
                    data-testid="now-line"
                    className="absolute top-1 -translate-x-1/2 rounded bg-foreground px-1 font-mono text-[11px] whitespace-nowrap text-background"
                  >
                    {clock(now)}
                  </span>
                </div>
              )}
            </div>
            <Row name={<span className="label-mono">Workflow · runs</span>} className="h-9">
              {ticks.map((t) => (
                <span key={t} className="label-mono absolute top-2.5 pl-1.5" style={{ left: `${pct(t)}%` }}>
                  {tickLabel(t)}
                </span>
              ))}
            </Row>
            <Row
              name={
                failed ? (
                  <span className="flex items-center gap-2 text-sm font-medium text-destructive">
                    <AlertTriangle className="size-4" /> {failed} run{failed > 1 ? 's' : ''} failed
                  </span>
                ) : (
                  <span className="flex items-center gap-2 text-sm font-medium text-success">
                    <CheckCircle2 className="size-4" /> All schedules healthy
                  </span>
                )
              }
            >
              <div className="absolute inset-x-2 inset-y-2 flex items-center rounded-md border border-dashed px-3 text-xs text-muted-foreground">
                <span className="sticky" style={{ left: NAME_COL + 20 }}>
                  {failed
                    ? `${failed} run${failed > 1 ? 's' : ''} failed in the last hour`
                    : 'Nothing failed in the last hour'}
                </span>
              </div>
            </Row>
            {rows.map((item) => (
              <Row
                key={item.workflowId}
                name={
                  <div className="min-w-0">
                    <Link
                      to="/workflows/$workflowId"
                      params={{ workflowId: item.workflowId }}
                      className="block truncate text-sm font-medium hover:underline"
                    >
                      {item.name}
                    </Link>
                    {describe(item).map((d) => (
                      <div key={d} className="truncate font-mono text-[11px] text-muted-foreground">
                        {d}
                      </div>
                    ))}
                    <div className="font-mono text-[11px] text-muted-foreground">{item.runs.length} runs</div>
                  </div>
                }
              >
                {/* ponytail: one popover per block; an every-minute cron draws 1440 per row a day. */}
                {blocks(item, now, slot).map((b) => (
                  <BlockView
                    key={`${b.kind}${b.start}`}
                    b={b}
                    item={item}
                    left={pct(b.start)}
                    width={pct(b.end) - pct(b.start)}
                  />
                ))}
              </Row>
            ))}
          </div>
        </div>
        <div className="flex justify-between px-3 py-2">
          <span className="label-mono">
            Showing {rows.length} of {all.length} schedules
          </span>
          <span className="label-mono">Outlined blocks are projected runs</span>
        </div>
      </div>
    </Page>
  )
}
