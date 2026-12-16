// Run: TZ=Asia/Kolkata pnpm dlx --allow-build=esbuild tsx src/lib/executions.check.ts
import { QueryClient, type InfiniteData } from '@tanstack/react-query'

import type { ExecutionFilter, ExecutionPage } from './api'
import { toFilter } from './executions'
import { keys } from './queries'
import { applyFrame } from './telemetry'

const ok = (cond: boolean, what: string) => {
  if (!cond) throw new Error(`executions check failed: ${what}`)
}
const same = (a: unknown, b: unknown) => ok(JSON.stringify(a) === JSON.stringify(b), JSON.stringify(a))

// Local days → UTC instants; `to` is exclusive at the next local midnight. Empty filters drop out.
same(toFilter({ status: 'FAILED', from: '2026-03-08', to: '2026-03-08' }), {
  status: 'FAILED',
  from: '2026-03-07T18:30:00.000Z',
  to: '2026-03-08T18:30:00.000Z',
})
same(toFilter({}), {})

// A new run is prepended only to lists whose filters it matches.
const qc = new QueryClient()
const lists: ExecutionFilter[] = [
  {},
  { mode: 'cron' },
  { mode: 'webhook' },
  { status: 'FAILED' },
  { to: '2026-12-14T00:00:00.000Z' },
  { from: '2026-12-14T00:00:00.000Z' },
]
for (const f of lists)
  qc.setQueryData<InfiniteData<ExecutionPage>>(keys.executions(f), {
    pages: [{ items: [], nextCursor: null }],
    pageParams: [undefined],
  })
applyFrame(qc, {
  type: 'EXECUTION_STARTED',
  executionId: 'e1',
  workflowId: 'w1',
  mode: 'webhook',
  serverTime: '2026-12-14T10:00:00.000Z',
})
same(
  lists.map((f) => qc.getQueryData<InfiniteData<ExecutionPage>>(keys.executions(f))!.pages[0]!.items.length),
  [1, 0, 1, 0, 0, 1],
)
console.log('executions ok')
