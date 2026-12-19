// Run: pnpm dlx --allow-build=esbuild tsx src/lib/timeline.check.ts
import { slowest, timeline } from './timeline'

const ok = (cond: boolean, what: string) => {
  if (!cond) throw new Error(`timeline check failed: ${what}`)
}
const run = (nodeId: string, at: number, durationMs: number, status = 'SUCCESS') => ({
  nodeId,
  status: status as 'SUCCESS',
  startedAt: new Date(Date.UTC(2026, 0, 1) + at).toISOString(),
  durationMs,
  itemCount: 1,
  error: null,
})

// a → (b ∥ c) → d: b and c overlap, so c gets a second lane; d reuses lane 0.
const t = timeline([run('d', 300, 10), run('c', 100, 150), run('a', 0, 100), run('b', 100, 50)])
const lane = Object.fromEntries(t.bars.map((b) => [b.nodeId, b.lane]))
ok(t.lanes === 2, `lanes ${t.lanes}`)
ok(lane.a === 0 && lane.b === 0 && lane.c === 1 && lane.d === 0, JSON.stringify(lane))
ok(t.total === 310, `total ${t.total}`)
ok(t.bars[0]?.nodeId === 'a' && t.bars[0]?.start === 0, 'sorted from zero')

// Skipped runs are never "slow"; zero-length runs still lay out.
ok(slowest([run('a', 0, 5), run('s', 0, 999, 'SKIPPED'), run('b', 0, 50)], 1)[0]?.nodeId === 'b', 'slowest')
ok(timeline([run('z', 0, 0)]).total === 1, 'zero duration')
console.log('timeline check ok')
