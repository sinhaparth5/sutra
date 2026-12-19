// Run: pnpm dlx --allow-build=esbuild tsx src/lib/telemetry.check.ts
import { QueryClient, type InfiniteData } from '@tanstack/react-query'

import type { ExecutionDetail, ExecutionPage, Stats } from './api'
import { duration, relative } from './format'
import { keys } from './queries'
import { edgeCount, flowEdge } from './graph'
import { applyFrame, backoff, foldOverlay, replayOverlay, type Frame } from './telemetry'

// No node types in the app tsconfig, so a two-line assert instead of node:assert.
const ok = (cond: boolean, what: string) => {
  if (!cond) throw new Error(`telemetry check failed: ${what}`)
}
const same = (a: unknown, b: unknown) => ok(JSON.stringify(a) === JSON.stringify(b), JSON.stringify(a))

const qc = new QueryClient()
const at = '2026-12-14T10:00:00.250Z'
const ids = { executionId: 'e1', workflowId: 'w1', serverTime: at }
const exec: ExecutionDetail = {
  id: 'e1',
  workflowId: 'w1',
  workflowVersion: 1,
  mode: 'manual',
  status: 'QUEUED',
  startedAt: at,
  finishedAt: null,
  error: null,
  retryOf: null,
  nodes: [],
}
qc.setQueryData(keys.execution('e1'), exec)
qc.setQueryData<InfiniteData<ExecutionPage>>(keys.executions(), {
  pages: [{ items: [exec], nextCursor: null }],
  pageParams: [undefined],
})

applyFrame(qc, { ...ids, type: 'NODE_RUNNING', nodeId: 't' })
applyFrame(qc, {
  ...ids,
  type: 'NODE_COMPLETED',
  nodeId: 't',
  status: 'SUCCESS',
  durationMs: 250,
  itemCount: { main: 2, error: 1 },
  error: '',
})
applyFrame(qc, { ...ids, type: 'EXECUTION_FINISHED', status: 'SUCCESS', error: '' })

const got = qc.getQueryData<ExecutionDetail>(keys.execution('e1'))!
same(got.status, 'SUCCESS')
same(got.finishedAt, at)
same(got.nodes, [
  {
    nodeId: 't',
    status: 'SUCCESS',
    startedAt: '2026-12-14T10:00:00.000Z',
    durationMs: 250,
    itemCount: 3,
    error: null,
  },
])
const list = qc.getQueryData<InfiniteData<ExecutionPage>>(keys.executions())!
same(list.pages[0]!.items[0]!.status, 'SUCCESS')
// A frame for an execution nobody loaded must not create a half-empty cache entry.
applyFrame(qc, { ...ids, executionId: 'e2', type: 'NODE_RUNNING', nodeId: 't' })
ok(qc.getQueryData(keys.execution('e2')) === undefined, 'e2 created')
ok(backoff(0) <= 500 && backoff(20) <= 30_000 && backoff(20) >= 15_000, 'backoff')

// EXECUTION_STARTED: prepended to lists it fits, once, and counted; no refetch.
const other = keys.executions({ workflowId: 'w9' })
qc.setQueryData<InfiniteData<ExecutionPage>>(other, {
  pages: [{ items: [], nextCursor: null }],
  pageParams: [undefined],
})
qc.setQueryData<Stats>(keys.stats, {
  since: at,
  activeWorkflows: 1,
  executions: 1,
  succeeded: 1,
  failed: 0,
  days: [],
  p50Ms: null,
  p95Ms: null,
  failing: [],
})
const started = { ...ids, executionId: 'e3', type: 'EXECUTION_STARTED', mode: 'cron' } as const
applyFrame(qc, started)
applyFrame(qc, started)
const top = qc.getQueryData<InfiniteData<ExecutionPage>>(keys.executions())!.pages[0]!.items
same(
  top.map((x) => [x.id, x.status]),
  [
    ['e3', 'RUNNING'],
    ['e1', 'SUCCESS'],
  ],
)
same(qc.getQueryData<InfiniteData<ExecutionPage>>(other)!.pages[0]!.items, [])
ok(qc.isFetching() === 0, 'refetched')
applyFrame(qc, { ...ids, executionId: 'e3', type: 'EXECUTION_FINISHED', status: 'FAILED', error: 'x' })
same(qc.getQueryData<Stats>(keys.stats), {
  since: at,
  activeWorkflows: 1,
  executions: 3,
  succeeded: 1,
  failed: 1,
  days: [],
  p50Ms: null,
  p95Ms: null,
  failing: [],
})

const t0 = Date.parse(at)
same(duration({ startedAt: at, finishedAt: null }), '—')
same(duration({ startedAt: at, finishedAt: '2026-12-14T10:00:01.750Z' }), '1.5 s')
same(duration({ startedAt: at, finishedAt: '2026-12-14T10:02:05.250Z' }), '2m 5s')
same(
  relative(at, t0 + 120_000),
  new Intl.RelativeTimeFormat(undefined, { numeric: 'auto' }).format(-2, 'minute'),
)
// Overlay: a new run of the followed workflow resets it; other executions' frames are ignored.
const w1 = { serverTime: at, workflowId: 'w1' }
const frames: Frame[] = [
  { ...w1, executionId: 'x', type: 'EXECUTION_STARTED', mode: 'webhook' },
  { ...w1, executionId: 'x', type: 'NODE_RUNNING', nodeId: 'a' },
  { ...w1, executionId: 'other', type: 'NODE_RUNNING', nodeId: 'b' },
  { ...w1, workflowId: 'w2', executionId: 'y', type: 'EXECUTION_STARTED', mode: 'manual' },
]
let ov = frames.reduce((o, f) => foldOverlay(o, f, 'w1'), { runs: {} } as ReturnType<typeof foldOverlay>)
same(ov, { executionId: 'x', mode: 'webhook', runs: { a: { status: 'RUNNING' } } })
const done = { ...w1, executionId: 'x', nodeId: 'a', durationMs: 5, error: '' } as const
ov = foldOverlay(ov, { ...done, type: 'NODE_COMPLETED', status: 'SUCCESS', itemCount: { true: 2, false: 1 } })
same(ov.runs.a, { status: 'SUCCESS', durationMs: 5, ports: { true: 2, false: 1 }, error: null })
// Replays follow only their execution, even when the workflow starts another.
same(
  foldOverlay(replayOverlay(exec), { ...w1, executionId: 'z', type: 'EXECUTION_STARTED', mode: 'cron' })
    .executionId,
  'e1',
)

// Edge badges: live per port; a stored run's total only when the source has one wired port.
const e = (s: string, port: string) => flowEdge({ source: s, sourcePort: port, target: 't', targetPort: 0 })
const branches = [e('a', 'true'), e('a', 'false'), e('b', 'main')]
same(
  branches.map((x) => edgeCount(x, branches, ov.runs)),
  [2, 1, undefined],
)
const stored = { a: { status: 'SUCCESS', items: 3 }, b: { status: 'SUCCESS', items: 4 } } as const
same(
  branches.map((x) => edgeCount(x, branches, stored)),
  [undefined, undefined, 4],
)
console.log('telemetry ok')
