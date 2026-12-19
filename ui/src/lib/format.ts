import type { Execution } from './api'

const rtf = new Intl.RelativeTimeFormat(undefined, { numeric: 'auto' })
export function relative(iso: string, now: number) {
  const s = Math.round((Date.parse(iso) - now) / 1000)
  const a = Math.abs(s)
  if (a < 60) return rtf.format(0, 'second') // "now": the 30 s render clock makes seconds noise
  if (a < 3600) return rtf.format(Math.round(s / 60), 'minute')
  if (a < 86400) return rtf.format(Math.round(s / 3600), 'hour')
  return rtf.format(Math.round(s / 86400), 'day')
}

export function duration(e: Pick<Execution, 'startedAt' | 'finishedAt'>) {
  if (!e.finishedAt) return '—'
  return ms(Date.parse(e.finishedAt) - Date.parse(e.startedAt))
}

export function ms(n: number) {
  if (n < 1000) return `${n} ms`
  if (n < 60_000) return `${(n / 1000).toFixed(1)} s`
  return `${Math.floor(n / 60_000)}m ${Math.round((n % 60_000) / 1000)}s`
}
