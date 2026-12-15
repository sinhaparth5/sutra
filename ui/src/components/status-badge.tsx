import { cn } from '@/lib/utils'

export type ExecutionStatus =
  'queued' | 'running' | 'success' | 'failed' | 'retrying' | 'canceled' | 'interrupted'

// Mirrors the legend in designs/: Confirmed → Queued, In progress → Running,
// Completed → Success, Missed → Failed, At risk → Retrying.
const styles: Record<ExecutionStatus, string> = {
  queued: 'border-border bg-card text-foreground',
  running: 'border-primary bg-primary text-primary-foreground',
  success: 'border-transparent bg-muted text-muted-foreground',
  failed: 'border-dashed border-destructive bg-destructive/10 text-destructive',
  retrying: 'border-warning bg-warning/10 text-warning',
  canceled: 'border-dashed border-border bg-card text-muted-foreground',
  interrupted: 'border-dashed border-warning bg-warning/10 text-warning',
}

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
