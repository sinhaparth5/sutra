// Status colours shared by StatusBadge and the schedules timeline.
export type ExecutionStatus =
  | 'queued'
  | 'running'
  | 'success'
  | 'failed'
  | 'retrying'
  | 'canceled'
  | 'interrupted'
  | 'missed'
  | 'upcoming'

// Mirrors the legend in designs/: Confirmed → Queued, In progress → Running,
// Completed → Success, Missed → Failed, At risk → Retrying.
export const styles: Record<ExecutionStatus, string> = {
  queued: 'border-border bg-card text-foreground',
  running: 'border-primary bg-primary text-primary-foreground',
  success: 'border-transparent bg-muted text-muted-foreground',
  failed: 'border-dashed border-destructive bg-destructive/10 text-destructive',
  retrying: 'border-warning bg-warning/10 text-warning',
  canceled: 'border-dashed border-border bg-card text-muted-foreground',
  interrupted: 'border-dashed border-warning bg-warning/10 text-warning',
  missed: 'border-warning bg-warning/15 text-warning',
  upcoming: 'border-border bg-card text-muted-foreground',
}
