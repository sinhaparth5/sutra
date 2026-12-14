// Run: pnpm dlx --allow-build=esbuild tsx src/lib/telemetry.check.ts
import { QueryClient, type InfiniteData } from '@tanstack/react-query'

import type { ExecutionDetail, ExecutionPage } from './api'
import { keys } from './queries'
import { applyFrame, backoff } from './telemetry'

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
console.log('telemetry ok')
