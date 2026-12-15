// Run: pnpm dlx --allow-build=esbuild tsx src/lib/workflows.check.ts
import { QueryClient } from '@tanstack/react-query'

import type { WorkflowListItem, WorkflowPage } from './api'
import { keys } from './queries'
import { applyFrame } from './telemetry'
import { applyView, parseImport, type Filters } from './workflows'

const ok = (cond: boolean, what: string) => {
  if (!cond) throw new Error(`workflows check failed: ${what}`)
}
const names = (ws: WorkflowListItem[]) => ws.map((w) => w.name).join(',')

const w = (name: string, o: Partial<WorkflowListItem> = {}): WorkflowListItem => ({
  id: name,
  name,
  active: false,
  version: 1,
  createdAt: '2026-12-01T00:00:00Z',
  updatedAt: '2026-12-01T00:00:00Z',
  triggers: ['manualTrigger'],
  nodeCount: 2,
  lastExecution: null,
  ...o,
})
const items = [
  w('Billing sync', {
    active: true,
    triggers: ['scheduleTrigger'],
    nodeCount: 5,
    lastExecution: { status: 'FAILED', startedAt: '2026-12-14T09:00:00Z' },
  }),
  w('alerts', {
    triggers: ['webhookTrigger', 'manualTrigger'],
    updatedAt: '2026-12-10T00:00:00Z',
    lastExecution: { status: 'SUCCESS', startedAt: '2026-12-14T10:00:00Z' },
  }),
  w('Cleanup'),
]
const none: Filters = { q: '', status: '', trigger: '', active: '' }

ok(
  names(applyView(items, none, { key: 'name', desc: false })) === 'alerts,Billing sync,Cleanup',
  'name sort is case-blind',
)
ok(
  names(applyView(items, none, { key: 'lastRun', desc: true })) === 'alerts,Billing sync,Cleanup',
  'never-run sorts last',
)
ok(names(applyView(items, none, { key: 'nodeCount', desc: true }))[0] === 'B', 'node count desc')
ok(names(applyView(items, { ...none, q: 'SYNC' }, { key: 'name', desc: false })) === 'Billing sync', 'search')
ok(
  names(applyView(items, { ...none, status: 'never' }, { key: 'name', desc: false })) === 'Cleanup',
  'never run',
)
ok(
  names(applyView(items, { ...none, trigger: 'manualTrigger' }, { key: 'name', desc: false })) ===
    'alerts,Cleanup',
  'trigger',
)
ok(
  names(applyView(items, { ...none, active: 'on' }, { key: 'name', desc: false })) === 'Billing sync',
  'active',
)

const def = { version: 1 as const, name: 'x', nodes: [], edges: [] }
ok(parseImport(JSON.stringify(def)).name === 'x', 'bare definition')
ok(parseImport(JSON.stringify({ id: 'w', definition: def })).name === 'x', 'wrapped definition')
let threw = false
try {
  parseImport('{"hello": 1}')
} catch {
  threw = true
}
ok(threw, 'rejects foreign json')

// Frames move a card's last run without a refetch.
const qc = new QueryClient()
qc.setQueryData<WorkflowPage>(keys.workflows, { items, nextCursor: null })
const base = { executionId: 'e9', workflowId: 'Cleanup', serverTime: '2026-12-15T00:00:00Z' }
applyFrame(qc, { ...base, type: 'EXECUTION_STARTED', mode: 'manual' })
const last = () =>
  qc.getQueryData<WorkflowPage>(keys.workflows)!.items.find((x) => x.id === 'Cleanup')!.lastExecution
ok(last()?.status === 'RUNNING' && last()?.startedAt === base.serverTime, 'started frame')
applyFrame(qc, { ...base, type: 'EXECUTION_FINISHED', status: 'SUCCESS', error: '' })
ok(last()?.status === 'SUCCESS', 'finished frame')

console.log('workflows ok')
