import type { Execution, Schedules } from './api'

export type View = 'day' | 'week'

/** Width of the timeline's workflow column, px. */
export const NAME_COL = 260
export const clock = (t: number) => new Date(t).toLocaleTimeString([], { hour: 'numeric', minute: '2-digit' })
export type Item = Schedules['items'][number]

/** The window shown: local midnight of `day` for one day or seven, as UTC ISO times. */
export function range(day: string, view: View) {
  const [y, m, d] = day.split('-').map(Number)
  const from = new Date(y!, m! - 1, d!)
  const to = new Date(y!, m! - 1, d! + (view === 'week' ? 7 : 1))
  return { from: from.toISOString(), to: to.toISOString() }
}

/** `day` moved by `n` days, as a local yyyy-mm-dd. */
export function shift(day: string, n: number) {
  const [y, m, d] = day.split('-').map(Number)
  return localDay(new Date(y!, m! - 1, d! + n))
}

export const localDay = (t: Date) =>
  `${t.getFullYear()}-${String(t.getMonth() + 1).padStart(2, '0')}-${String(t.getDate()).padStart(2, '0')}`

export type Block =
  | { kind: 'run'; start: number; end: number; run: Execution }
  | { kind: 'missed' | 'upcoming'; start: number; end: number; triggerId: string }

/**
 * A row's blocks, oldest first. Runs span start → finish (now while running); missed and upcoming
 * fires get `slot` ms so they stay visible. A fire that a run has since covered is dropped, so a
 * projection turns into the real block as soon as the refetch after EXECUTION_STARTED lands.
 */
export function blocks(item: Item, now: number, slot: number): Block[] {
  const runs = item.runs.map((run) => {
    const start = Date.parse(run.startedAt)
    return { kind: 'run' as const, start, end: run.finishedAt ? Date.parse(run.finishedAt) : now, run }
  })
  const covered = (at: number) => runs.some((r) => r.start >= at && r.start < at + 60_000)
  const fires = (kind: 'missed' | 'upcoming', list: Item['upcoming']) =>
    list.flatMap(({ at, triggerId }) => {
      const start = Date.parse(at)
      return covered(start) ? [] : [{ kind, start, end: start + slot, triggerId }]
    })
  return [...runs, ...fires('missed', item.missed), ...fires('upcoming', item.upcoming)].sort(
    (a, b) => a.start - b.start,
  )
}

/** Runs that failed in the hour before `now`, across rows. */
export const failedLastHour = (items: Item[], now: number) =>
  items.reduce(
    (n, i) =>
      n + i.runs.filter((r) => r.status === 'FAILED' && now - Date.parse(r.startedAt) < 3_600_000).length,
    0,
  )

/** "0 9 * * 1-5 · Asia/Kolkata" for each trigger. */
export const describe = (item: Item) =>
  item.triggers.map((t) => `${t.cron ?? `every ${t.interval}s`} · ${t.timezone}`)
