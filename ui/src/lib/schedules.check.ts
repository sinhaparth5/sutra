// Run: TZ=Asia/Kolkata pnpm dlx --allow-build=esbuild tsx src/lib/schedules.check.ts
import { QueryClient } from '@tanstack/react-query'

import type { Execution, Schedules } from './api'
import { blocks, describe, failedLastHour, range, shift, type Item } from './schedules'
import { keys } from './queries'
import { applyFrame } from './telemetry'

const ok = (cond: boolean, what: string) => {
  if (!cond) throw new Error(`schedules check failed: ${what}`)
}
const same = (a: unknown, b: unknown) => ok(JSON.stringify(a) === JSON.stringify(b), JSON.stringify(a))

same(range('2026-03-08', 'day'), { from: '2026-03-07T18:30:00.000Z', to: '2026-03-08T18:30:00.000Z' })
same(range('2026-12-30', 'week').to, '2027-01-05T18:30:00.000Z')
same([shift('2026-12-31', 1), shift('2026-03-01', -1)], ['2027-01-01', '2026-02-28'])

const run = (startedAt: string, finishedAt: string | null, status: Execution['status']): Execution => ({
  id: startedAt,
  workflowId: 'w',
  workflowVersion: 1,
  mode: 'cron',
  status,
  startedAt,
  finishedAt,
  error: null,
  retryOf: null,
})
const now = Date.parse('2026-03-08T10:30:00Z')
const item: Item = {
  workflowId: 'w',
  name: 'Hourly',
  triggers: [{ id: 't', cron: '0 * * * *', interval: null, timezone: 'UTC' }],
  runs: [
    run('2026-03-08T09:00:01Z', '2026-03-08T09:00:03Z', 'FAILED'),
    run('2026-03-08T10:00:02Z', null, 'RUNNING'),
  ],
  missed: [{ at: '2026-03-08T08:00:00Z', triggerId: 't' }],
  // 10:00 has fired since the payload was built: its run covers it, so the projection drops.
  upcoming: ['10:00', '11:00'].map((h) => ({ at: `2026-03-08T${h}:00Z`, triggerId: 't' })),
}
const b = blocks(item, now, 1000)
same(
  b.map((x) => [x.kind, new Date(x.start).toISOString().slice(11, 16), x.end - x.start]),
  [
    ['missed', '08:00', 1000],
    ['run', '09:00', 2000],
    ['run', '10:00', 1_798_000], // running: stretches to now
    ['upcoming', '11:00', 1000],
  ],
)
same(failedLastHour([item], Date.parse('2026-03-08T09:30:00Z')), 1)
same(failedLastHour([item], now), 0) // 89 min ago
same(
  describe({
    ...item,
    triggers: [...item.triggers, { id: 'i', cron: null, interval: 300, timezone: 'UTC' }],
  }),
  ['0 * * * * · UTC', 'every 300s · UTC'],
)

// A cron start or any finish marks the timeline stale, so projections turn into real runs live.
const qc = new QueryClient()
const sched: Schedules = { from: '', to: '', items: [] }
qc.setQueryData(keys.schedules('a', 'b'), sched)
const stale = () => qc.getQueryState(keys.schedules('a', 'b'))!.isInvalidated
const base = { serverTime: '2026-03-08T10:00:00Z', executionId: 'e', workflowId: 'w' }
applyFrame(qc, { ...base, type: 'EXECUTION_STARTED', mode: 'manual' })
ok(!stale(), 'manual start leaves schedules alone')
applyFrame(qc, { ...base, type: 'EXECUTION_STARTED', mode: 'cron' })
ok(stale(), 'cron start invalidates schedules')

console.log('schedules ok')
