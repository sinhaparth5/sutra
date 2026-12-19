import type { Schemas } from './api'

type Run = Schemas['NodeRunSummary']
export type Bar = Run & { start: number; end: number; lane: number }

/** Node runs as bars in ms from the first start; overlapping runs (parallel branches) get their own lane. */
export function timeline(runs: Run[]) {
  const t0 = Math.min(...runs.map((r) => Date.parse(r.startedAt)))
  const laneEnds: number[] = []
  const bars = runs
    .map((r) => {
      const start = Date.parse(r.startedAt) - t0
      return { ...r, start, end: start + r.durationMs, lane: 0 }
    })
    .sort((a, b) => a.start - b.start || a.end - b.end)
  for (const b of bars) {
    const free = laneEnds.findIndex((end) => end <= b.start)
    b.lane = free === -1 ? laneEnds.push(0) - 1 : free
    laneEnds[b.lane] = b.end
  }
  return { bars, lanes: laneEnds.length, total: Math.max(1, ...bars.map((b) => b.end)) }
}

export const slowest = (runs: Run[], n = 3) =>
  runs
    .filter((r) => r.status !== 'SKIPPED')
    .toSorted((a, b) => b.durationMs - a.durationMs)
    .slice(0, n)
