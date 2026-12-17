import { useQuery } from '@tanstack/react-query'
import { createFileRoute, Link } from '@tanstack/react-router'
import { Check, ChevronRight, CircleCheck, CircleX, Play, Workflow, type LucideIcon } from 'lucide-react'

import noData from '@/assets/illustrations/no-data.svg?raw'
import scheduleArt from '@/assets/illustrations/schedule.svg?raw'
import welcome from '@/assets/illustrations/welcome-aboard.svg?raw'
import { EmptyState, Illustration } from '@/components/illustration'

import { Page } from '@/components/page'
import { StatusBadge, type ExecutionStatus as BadgeStatus } from '@/components/status-badge'
import { Table, TableBody, TableCell, TableHead, TableHeader, TableRow } from '@/components/ui/table'
import { duration, relative } from '@/lib/format'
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
  brand: 'bg-brand-soft text-brand',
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
      className="group flex flex-col gap-4 rounded-xl border bg-card p-4 shadow-xs transition-shadow hover:shadow-md"
    >
      <div className="flex items-start justify-between">
        <span className={cn('grid size-10 place-items-center rounded-xl', tones[props.tone])}>
          <props.icon className="size-5" />
        </span>
        <ChevronRight className="size-4 text-muted-foreground transition-transform group-hover:translate-x-0.5" />
      </div>
      <div>
        <div className="text-3xl font-semibold tabular-nums tracking-tight">{props.value}</div>
        <div className="text-sm text-muted-foreground">{props.caption}</div>
      </div>
    </Link>
  )
}

const greeting = (h: number) => (h < 12 ? 'Good morning' : h < 18 ? 'Good afternoon' : 'Good evening')

// First steps, ticked off from real data; hidden once all are done.
function GetStarted(props: { steps: { label: string; done: boolean; to: string }[] }) {
  const left = props.steps.filter((s) => !s.done).length
  if (!left) return null
  return (
    <section className="flex flex-col gap-6 overflow-hidden rounded-xl border bg-panel p-6 sm:flex-row sm:items-center">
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
                className="flex items-center gap-3 rounded-lg border bg-background px-3 py-2.5 text-sm hover:border-brand"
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
          icon={CircleX}
          tone="danger"
          value={String(stats?.failed ?? '—')}
          caption="Failed (24 h)"
          to="/executions"
        />
      </div>

      <div className="grid gap-4 xl:grid-cols-3">
        <section className="rounded-xl border bg-card shadow-xs xl:col-span-2">
          <h2 className="border-b px-4 py-3 text-sm font-medium">Recent executions</h2>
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

        <section className="rounded-xl border bg-card shadow-xs">
          <h2 className="border-b px-4 py-3 text-sm font-medium">Upcoming cron runs</h2>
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
