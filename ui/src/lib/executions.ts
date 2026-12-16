import type { Execution, ExecutionFilter } from './api'

/** Filters as they sit in the URL: dates are local yyyy-mm-dd, both ends inclusive. */
export type Search = {
  workflowId?: string
  status?: Execution['status']
  mode?: Execution['mode']
  from?: string
  to?: string
}

/** URL filters → the API's: local days become UTC instants, `to` covers its whole day. */
export function toFilter(s: Search): ExecutionFilter {
  const at = (d: string, plusDays = 0) => {
    const t = new Date(`${d}T00:00`)
    t.setDate(t.getDate() + plusDays)
    return t.toISOString()
  }
  return Object.fromEntries(
    Object.entries({
      workflowId: s.workflowId,
      status: s.status,
      mode: s.mode,
      from: s.from && at(s.from),
      to: s.to && at(s.to, 1),
    }).filter(([, v]) => v),
  )
}
