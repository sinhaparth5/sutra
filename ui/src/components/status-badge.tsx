import { cn } from '@/lib/utils'

import { styles, type ExecutionStatus } from '@/lib/status'

export type { ExecutionStatus }

export function StatusBadge({ status, className }: { status: ExecutionStatus; className?: string }) {
  return (
    <span
      className={cn(
        'inline-flex items-center gap-1.5 rounded-md border px-1.5 py-0.5 font-mono text-[11px] uppercase tracking-wide',
        styles[status],
        className,
      )}
    >
      {status === 'running' && <span className="size-1.5 animate-pulse rounded-full bg-current" />}
      {status}
    </span>
  )
}
