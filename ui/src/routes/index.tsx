import { useQuery } from '@tanstack/react-query'
import { createFileRoute, Link } from '@tanstack/react-router'
import { useState } from 'react'
import { ArrowUpRight, Check, CircleCheck, Play, Timer, Workflow, type LucideIcon } from 'lucide-react'

import noData from '@/assets/illustrations/iso-empty.svg?raw'
import scheduleArt from '@/assets/illustrations/iso-calendar.svg?raw'
import welcome from '@/assets/illustrations/iso-workflow.svg?raw'
import { EmptyState, Illustration } from '@/components/illustration'

import { Page } from '@/components/page'
import { StatusBadge, type ExecutionStatus as BadgeStatus } from '@/components/status-badge'
import { Table, TableBody, TableCell, TableHead, TableHeader, TableRow } from '@/components/ui/table'
import { ToggleGroup, ToggleGroupItem } from '@/components/ui/toggle-group'
import type { Stats } from '@/lib/api'
import { duration, ms, relative } from '@/lib/format'
import {
  credentialsQuery,
  executionsQuery,
  meQuery,
  schedulesQuery,
  statsQuery,
  useCredentials,
  useExecutions,
  useMe,
  useStats,
  useWorkflows,
  workflowsQuery,
} from '@/lib/queries'
import { useNow } from '@/lib/use-now'
import { cn } from '@/lib/utils'

export const Route = createFileRoute('/')({
  loader: ({ context: { queryClient: qc } }) =>
    Promise.all([
      qc.ensureQueryData(statsQuery()),
      qc.ensureInfiniteQueryData(executionsQuery()),
      qc.ensureQueryData(workflowsQuery()),
      qc.ensureQueryData(schedulesQuery()),
      qc.ensureQueryData(credentialsQuery()),
      qc.ensureQueryData(meQuery()),
    ]),
  head: () => ({ meta: [{ title: 'Overview · sutra' }] }),
  component: Overview,
})

const tones = {
  brand: 'bg-brand text-brand-foreground',
  info: 'bg-info/12 text-info',
  success: 'bg-success/12 text-success',
  danger: 'bg-destructive/10 text-destructive',
}

function Kpi(props: {
  icon: LucideIcon
  tone: keyof typeof tones
  value: string
  caption: string
  to: '/workflows' | '/executions'
}) {
  return (
    <Link
      to={props.to}
      className="group flex flex-col gap-6 rounded-3xl bg-card p-5 ring-1 ring-foreground/5 transition-colors hover:bg-muted"
    >
      <div className="flex items-center justify-between gap-2">
        <span className="flex items-center gap-2 text-sm font-medium">
          <span className={cn('grid size-7 place-items-center rounded-lg', tones[props.tone])}>
            <props.icon className="size-4" />
          </span>
          {props.caption}
        </span>
        <span className="grid size-8 place-items-center rounded-full bg-background transition-transform group-hover:rotate-45">
          <ArrowUpRight className="size-4" />
        </span>
      </div>
      <div className="text-4xl font-medium tabular-nums tracking-tight">{props.value}</div>
    </Link>
  )
}

const bars = [
  { key: 'succeeded', label: 'succeeded', className: 'bg-foreground' },
  { key: 'failed', label: 'failed', className: 'bg-destructive' },
  { key: 'canceled', label: 'canceled', className: 'bg-muted-foreground/40' },
] as const

// Stacked runs per day. Plain divs, no chart library: bar heights are percentages of the
// busiest day.
const rangeItem =
  'h-8 rounded-full! border bg-background px-3 text-xs data-[state=on]:border-brand data-[state=on]:bg-brand data-[state=on]:text-brand-foreground'

function RunsChart(props: { days: Stats['days'] }) {
  const [range, setRange] = useState('7')
  const days = props.days.slice(-Number(range))
  const max = Math.max(1, ...days.map((d) => d.succeeded + d.failed + d.canceled))
  return (
    <section className="rounded-3xl bg-card ring-1 ring-foreground/5">
      <div className="flex items-center justify-between gap-2 pr-4">
        <h2 className="section-title">Runs per day</h2>
        <div className="flex items-center gap-4">
          <ul className="hidden gap-3 text-xs text-muted-foreground sm:flex">
            {bars.map((b) => (
              <li key={b.key} className="flex items-center gap-1.5">
                <span className={cn('size-2 rounded-full', b.className)} />
                {b.label}
              </li>
            ))}
          </ul>
          <ToggleGroup
            type="single"
            size="sm"
            aria-label="Chart range"
            className="gap-1"
            value={range}
            onValueChange={(v) => v && setRange(v)}
          >
            <ToggleGroupItem value="7" className={rangeItem}>
              7 days
            </ToggleGroupItem>
            <ToggleGroupItem value="30" className={rangeItem}>
              30 days
            </ToggleGroupItem>
          </ToggleGroup>
        </div>
      </div>
      <div className="flex h-48 items-end gap-1.5 px-5 pt-4">
        {days.map((d, i) => {
          const total = d.succeeded + d.failed + d.canceled
          return (
            <div
              key={d.date}
              data-testid="day-bar"
              title={`${d.date}: ${total} runs, ${d.succeeded} succeeded, ${d.failed} failed, ${d.canceled} canceled`}
              className="flex h-full min-w-0 flex-1 flex-col-reverse overflow-hidden rounded-full hover:bg-muted"
            >
              {bars.map((b) => (
                <div
                  key={b.key}
                  // Today's bar is the lime one, like the highlighted bar in designs/.
                  className={cn(
                    'w-full',
                    b.key === 'succeeded' && i === days.length - 1 ? 'bg-brand' : b.className,
                  )}
                  style={{ height: `${(100 * d[b.key]) / max}%` }}
                />
              ))}
            </div>
          )
        })}
      </div>
      <div className="flex justify-between px-5 pt-2 pb-4 font-mono text-[11px] text-muted-foreground">
        <span>{days[0]?.date.slice(5)}</span>
        <span>today</span>
      </div>
    </section>
  )
}

const greeting = (h: number) => (h < 12 ? 'Good morning' : h < 18 ? 'Good afternoon' : 'Good evening')

// First steps, ticked off from real data; hidden once all are done.
function GetStarted(props: { steps: { label: string; done: boolean; to: string }[] }) {
  const left = props.steps.filter((s) => !s.done).length
  if (!left) return null
  return (
    <section className="flex flex-col gap-6 overflow-hidden rounded-3xl bg-brand-soft p-6 sm:flex-row sm:items-center">
      <div className="flex-1 space-y-4">
        <div>
          <h2 className="text-lg font-semibold">Get started with sutra</h2>
          <p className="text-sm text-muted-foreground">
            {props.steps.length - left} of {props.steps.length} done. Each step takes about a minute.
          </p>
        </div>
        <ol className="grid gap-2 sm:grid-cols-2">
          {props.steps.map((s) => (
            <li key={s.label}>
              <Link
                to={s.to}
                className="flex items-center gap-3 rounded-full bg-background px-3 py-2.5 text-sm ring-1 ring-foreground/5 hover:ring-foreground/20"
              >
                <span
                  className={cn(
                    'grid size-5 shrink-0 place-items-center rounded-full border',
                    s.done && 'border-success bg-success text-white',
                  )}
                >
                  {s.done && <Check className="size-3" />}
                </span>
                <span className={cn(s.done && 'text-muted-foreground line-through')}>{s.label}</span>
              </Link>
            </li>
          ))}
        </ol>
      </div>
      <Illustration svg={welcome} className="hidden w-36 shrink-0 md:block" />
    </section>
  )
}

function Overview() {
  const now = useNow()
  const { data: stats } = useStats()
  const { data: executions } = useExecutions()
  const { data: workflows } = useWorkflows()
  const { data: schedules } = useQuery({ ...schedulesQuery(), refetchInterval: 60_000 })
  const { data: credentials } = useCredentials()
  const { data: me } = useMe()

  const names = new Map(workflows?.items.map((w) => [w.id, w.name]))
  const recent = executions?.pages[0]?.items.slice(0, 10) ?? []
  const finished = (stats?.succeeded ?? 0) + (stats?.failed ?? 0)
  const upcoming = (schedules?.items ?? [])
    .flatMap((w) => w.upcoming.map((u) => ({ ...u, workflowId: w.workflowId, name: w.name })))
    .filter((u) => Date.parse(u.at) > now)
    .sort((a, b) => a.at.localeCompare(b.at))
    .slice(0, 5)

  return (
    <Page
      title={`${greeting(new Date(now).getHours())}${me?.name ? `, ${me.name}` : ''}`}
      description={
        stats?.executions
          ? `${stats.executions} executions in the last 24 hours, ${stats.failed} failed.`
          : 'Workflow health over the last 24 hours.'
      }
    >
      <GetStarted
        steps={[
          { label: 'Create your first workflow', done: !!workflows?.items.length, to: '/workflows' },
          { label: 'Add a credential', done: !!credentials?.length, to: '/credentials' },
          { label: 'Activate a workflow', done: !!stats?.activeWorkflows, to: '/workflows' },
          { label: 'Watch it run', done: !!stats?.executions, to: '/executions' },
        ]}
      />
      <div className="grid gap-4 sm:grid-cols-2 xl:grid-cols-4">
        <Kpi
          icon={Workflow}
          tone="brand"
          value={String(stats?.activeWorkflows ?? '—')}
          caption="Active workflows"
          to="/workflows"
        />
        <Kpi
          icon={Play}
          tone="info"
          value={String(stats?.executions ?? '—')}
          caption="Executions (24 h)"
          to="/executions"
        />
        <Kpi
          icon={CircleCheck}
          tone="success"
          value={finished ? `${((100 * (stats?.succeeded ?? 0)) / finished).toFixed(1)}%` : '—'}
          caption="Success rate (24 h)"
          to="/executions"
        />
        <Kpi
          icon={Timer}
          tone="brand"
          value={stats?.p95Ms == null ? '—' : ms(stats.p95Ms)}
          caption={`p95 duration (24 h)${stats?.p50Ms == null ? '' : `, median ${ms(stats.p50Ms)}`}`}
          to="/executions"
        />
      </div>

      <div className="grid gap-4 xl:grid-cols-3">
        <div className="xl:col-span-2">
          <RunsChart days={stats?.days ?? []} />
        </div>
        <section className="rounded-3xl bg-card ring-1 ring-foreground/5">
          <h2 className="section-title">Failing (7 days)</h2>
          <ul className="divide-y">
            {(stats?.failing ?? []).map((f) => (
              <li key={f.workflowId}>
                <Link
                  to="/executions/$executionId"
                  params={{ executionId: f.lastExecutionId }}
                  className="flex items-center justify-between gap-2 px-4 py-2.5 text-sm hover:bg-muted"
                >
                  <span className="truncate">{f.name}</span>
                  <span className="shrink-0 text-xs text-muted-foreground" title={f.lastFailedAt}>
                    <span className="font-medium text-destructive tabular-nums">{f.failed} failed</span> ·{' '}
                    last {relative(f.lastFailedAt, now)}
                  </span>
                </Link>
              </li>
            ))}
            {!stats?.failing.length && (
              <li className="flex items-center gap-2 px-4 py-6 text-sm text-muted-foreground">
                <CircleCheck className="size-4 text-success" /> No failures in the last 7 days.
              </li>
            )}
          </ul>
        </section>
      </div>

      <div className="grid gap-4 xl:grid-cols-3">
        <section className="rounded-3xl bg-card ring-1 ring-foreground/5 xl:col-span-2">
          <h2 className="section-title">Recent executions</h2>
          <Table>
            <TableHeader>
              <TableRow>
                <TableHead className="pl-4">Workflow</TableHead>
                <TableHead>Status</TableHead>
                <TableHead>Mode</TableHead>
                <TableHead className="text-right">Duration</TableHead>
                <TableHead className="pr-4 text-right">Started</TableHead>
              </TableRow>
            </TableHeader>
            <TableBody>
              {recent.map((e) => (
                <TableRow key={e.id}>
                  <TableCell className="pl-4">
                    <Link
                      to="/executions/$executionId"
                      params={{ executionId: e.id }}
                      className="hover:underline"
                    >
                      {(e.workflowId && names.get(e.workflowId)) ?? e.workflowId ?? 'CLI run'}
                    </Link>
                  </TableCell>
                  <TableCell>
                    <StatusBadge status={e.status.toLowerCase() as BadgeStatus} />
                  </TableCell>
                  <TableCell className="text-muted-foreground">{e.mode}</TableCell>
                  <TableCell className="text-right font-mono text-xs">{duration(e)}</TableCell>
                  <TableCell className="pr-4 text-right text-muted-foreground" title={e.startedAt}>
                    {relative(e.startedAt, now)}
                  </TableCell>
                </TableRow>
              ))}
              {!recent.length && (
                <TableRow>
                  <TableCell colSpan={5} className="p-0">
                    <EmptyState
                      svg={noData}
                      title="No executions yet"
                      className="border-0 bg-transparent py-8 [&>div:first-child]:w-32"
                    >
                      Runs show up here the moment a trigger fires or you press Run in the editor.
                    </EmptyState>
                  </TableCell>
                </TableRow>
              )}
            </TableBody>
          </Table>
        </section>

        <section className="rounded-3xl bg-card ring-1 ring-foreground/5">
          <h2 className="section-title">Upcoming cron runs</h2>
          <ul className="divide-y">
            {upcoming.map((u) => (
              <li
                key={`${u.workflowId}:${u.triggerId}:${u.at}`}
                className="flex items-center justify-between gap-2 px-4 py-2.5 text-sm"
              >
                <span className="truncate">{u.name}</span>
                <span className="shrink-0 font-mono text-xs text-muted-foreground" title={u.at}>
                  {relative(u.at, now)}
                </span>
              </li>
            ))}
            {!upcoming.length && (
              <li>
                <EmptyState
                  svg={scheduleArt}
                  title="Nothing scheduled"
                  className="border-0 bg-transparent py-8 [&>div:first-child]:w-32"
                >
                  Add a Cron trigger to a workflow and activate it.
                </EmptyState>
              </li>
            )}
          </ul>
        </section>
      </div>
    </Page>
  )
}
