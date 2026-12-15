import { useQuery } from '@tanstack/react-query'
import { createFileRoute, Link } from '@tanstack/react-router'
import { ChevronRight, CircleCheck, CircleX, Play, Workflow, type LucideIcon } from 'lucide-react'
import { useEffect, useState } from 'react'

import { Page } from '@/components/page'
import { StatusBadge, type ExecutionStatus as BadgeStatus } from '@/components/status-badge'
import { Table, TableBody, TableCell, TableHead, TableHeader, TableRow } from '@/components/ui/table'
import { duration, relative } from '@/lib/format'
import {
  executionsQuery,
  schedulesQuery,
  statsQuery,
  useExecutions,
  useStats,
  useWorkflows,
  workflowsQuery,
} from '@/lib/queries'

export const Route = createFileRoute('/')({
  loader: ({ context: { queryClient: qc } }) =>
    Promise.all([
      qc.ensureQueryData(statsQuery()),
      qc.ensureInfiniteQueryData(executionsQuery()),
      qc.ensureQueryData(workflowsQuery()),
      qc.ensureQueryData(schedulesQuery()),
    ]),
  head: () => ({ meta: [{ title: 'Overview · sutra' }] }),
  component: Overview,
})

/** Re-renders every 30 s so relative times keep moving. */
function useNow() {
  const [now, setNow] = useState(Date.now)
  useEffect(() => {
    const t = setInterval(() => setNow(Date.now()), 30_000)
    return () => clearInterval(t)
  }, [])
  return now
}

function Kpi(props: { icon: LucideIcon; value: string; caption: string; to: '/workflows' | '/executions' }) {
  return (
    <div className="flex flex-col gap-4 rounded-xl border bg-card p-4">
      <div className="flex items-start justify-between">
        <span className="grid size-9 place-items-center rounded-lg bg-foreground text-background">
          <props.icon className="size-4" />
        </span>
        <Link
          to={props.to}
          className="flex items-center gap-0.5 text-sm text-muted-foreground hover:text-foreground"
        >
          View details <ChevronRight className="size-4" />
        </Link>
      </div>
      <div>
        <div className="text-2xl font-semibold tabular-nums tracking-tight">{props.value}</div>
        <div className="text-sm text-muted-foreground">{props.caption}</div>
      </div>
    </div>
  )
}

function Overview() {
  const now = useNow()
  const { data: stats } = useStats()
  const { data: executions } = useExecutions()
  const { data: workflows } = useWorkflows()
  const { data: schedules } = useQuery({ ...schedulesQuery(), refetchInterval: 60_000 })

  const names = new Map(workflows?.items.map((w) => [w.id, w.name]))
  const recent = executions?.pages[0]?.items.slice(0, 10) ?? []
  const finished = (stats?.succeeded ?? 0) + (stats?.failed ?? 0)
  const upcoming = (schedules?.items ?? [])
    .flatMap((w) => w.upcoming.map((u) => ({ ...u, workflowId: w.workflowId, name: w.name })))
    .filter((u) => Date.parse(u.at) > now)
    .sort((a, b) => a.at.localeCompare(b.at))
    .slice(0, 5)

  return (
    <Page title="Overview" description="Workflow health over the last 24 hours.">
      <div className="grid gap-4 sm:grid-cols-2 xl:grid-cols-4">
        <Kpi
          icon={Workflow}
          value={String(stats?.activeWorkflows ?? '—')}
          caption="Active workflows"
          to="/workflows"
        />
        <Kpi
          icon={Play}
          value={String(stats?.executions ?? '—')}
          caption="Executions (24 h)"
          to="/executions"
        />
        <Kpi
          icon={CircleCheck}
          value={finished ? `${((100 * (stats?.succeeded ?? 0)) / finished).toFixed(1)}%` : '—'}
          caption="Success rate (24 h)"
          to="/executions"
        />
        <Kpi icon={CircleX} value={String(stats?.failed ?? '—')} caption="Failed (24 h)" to="/executions" />
      </div>

      <div className="grid gap-4 xl:grid-cols-3">
        <section className="rounded-xl border bg-card xl:col-span-2">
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
                  <TableCell colSpan={5} className="py-8 text-center text-muted-foreground">
                    No executions yet.
                  </TableCell>
                </TableRow>
              )}
            </TableBody>
          </Table>
        </section>

        <section className="rounded-xl border bg-card">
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
              <li className="px-4 py-8 text-center text-sm text-muted-foreground">
                Nothing scheduled in the next 24 h.
              </li>
            )}
          </ul>
        </section>
      </div>
    </Page>
  )
}
