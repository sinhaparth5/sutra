import type { Definition, ExecutionStatus, WorkflowListItem } from './api'

export type Filters = {
  q: string
  status: ExecutionStatus | 'never' | ''
  trigger: string
  active: 'on' | 'off' | ''
}
export type SortKey = 'name' | 'lastRun' | 'nodeCount' | 'updatedAt'
export type Sort = { key: SortKey; desc: boolean }

const sortValue: Record<SortKey, (w: WorkflowListItem) => string | number> = {
  name: (w) => w.name.toLowerCase(),
  lastRun: (w) => w.lastExecution?.startedAt ?? '',
  nodeCount: (w) => w.nodeCount,
  updatedAt: (w) => w.updatedAt,
}

/** Search, filter and sort happen client-side: the list is at most 200 rows (see workflowsQuery). */
export function applyView(items: WorkflowListItem[], f: Filters, sort: Sort) {
  const q = f.q.trim().toLowerCase()
  const get = sortValue[sort.key]
  return items
    .filter(
      (w) =>
        (!q || w.name.toLowerCase().includes(q)) &&
        (!f.status || (w.lastExecution?.status ?? 'never') === f.status) &&
        (!f.trigger || w.triggers.includes(f.trigger)) &&
        (!f.active || w.active === (f.active === 'on')),
    )
    .toSorted((a, b) => {
      const x = get(a),
        y = get(b)
      return (x < y ? -1 : x > y ? 1 : 0) * (sort.desc ? -1 : 1)
    })
}

/** Accepts an exported definition, a full workflow from the API, or `{definition}`. */
export function parseImport(text: string): Definition {
  const j = JSON.parse(text) as { definition?: Definition } & Partial<Definition>
  const d = j.definition ?? j
  if (!Array.isArray(d.nodes) || typeof d.name !== 'string') throw new Error('not a sutra workflow')
  return d as Definition
}

/** "Manual", "Cron", "Webhook", "Form" for the trigger badge. */
export const triggerLabel = (type: string) =>
  ({ manualTrigger: 'Manual', scheduleTrigger: 'Cron', webhookTrigger: 'Webhook', formTrigger: 'Form' })[
    type
  ] ?? type
