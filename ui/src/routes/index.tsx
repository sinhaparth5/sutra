import { createFileRoute } from '@tanstack/react-router'

import { Page } from '@/components/page'
import { StatusBadge, type ExecutionStatus } from '@/components/status-badge'

const legend: ExecutionStatus[] = ['queued', 'running', 'success', 'failed', 'retrying']

export const Route = createFileRoute('/')({
  head: () => ({ meta: [{ title: 'Overview · sutra' }] }),
  component: () => (
    <Page title="Overview" description="Workflow health at a glance.">
      <div className="flex flex-wrap items-center gap-2">
        <span className="label-mono mr-1">Status legend</span>
        {legend.map((s) => (
          <StatusBadge key={s} status={s} />
        ))}
      </div>
      <div className="grid h-64 place-items-center rounded-xl border border-dashed bg-muted/40">
        <span className="label-mono">KPI cards arrive in Phase 4</span>
      </div>
    </Page>
  ),
})
