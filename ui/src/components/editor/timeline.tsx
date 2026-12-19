import { Dialog, DialogContent, DialogDescription, DialogHeader, DialogTitle } from '@/components/ui/dialog'
import type { ExecutionDetail } from '@/lib/api'
import { ms } from '@/lib/format'
import { styles, type ExecutionStatus } from '@/lib/status'
import { slowest, timeline } from '@/lib/timeline'
import { cn } from '@/lib/utils'

const tone: Record<string, ExecutionStatus> = {
  SUCCESS: 'success',
  FAILED: 'failed',
  CANCELED: 'canceled',
  SKIPPED: 'upcoming',
}

/** One bar per node run on a shared time axis; a lane per branch that ran in parallel. */
export function Timeline(props: {
  execution: ExecutionDetail
  nameOf: (nodeId: string) => string
  onPick: (nodeId: string) => void
  onOpenChange: (open: boolean) => void
}) {
  const runs = props.execution.nodes
  const { bars, lanes, total } = timeline(runs)
  return (
    <Dialog open onOpenChange={props.onOpenChange}>
      <DialogContent className="flex max-h-[85svh] flex-col gap-4 sm:max-w-[min(96vw,1100px)]">
        <DialogHeader>
          <DialogTitle>Timeline</DialogTitle>
          <DialogDescription>
            {runs.length} node runs over {ms(total)}
            {lanes > 1 && ` · up to ${lanes} at once`}
          </DialogDescription>
        </DialogHeader>
        {!runs.length ? (
          <p className="text-sm text-muted-foreground">No node has run yet.</p>
        ) : (
          <>
            <div className="flex flex-wrap gap-2" aria-label="Slowest nodes">
              {slowest(runs).map((r) => (
                <button
                  key={r.nodeId}
                  type="button"
                  onClick={() => props.onPick(r.nodeId)}
                  className="rounded-lg border px-3 py-1.5 text-left text-sm hover:bg-muted"
                >
                  <span className="font-medium">{props.nameOf(r.nodeId)}</span>{' '}
                  <span className="font-mono text-xs text-muted-foreground tabular-nums">
                    {ms(r.durationMs)} · {Math.round((r.durationMs / total) * 100)}%
                  </span>
                </button>
              ))}
            </div>
            <div className="min-h-0 overflow-auto rounded-lg border p-2">
              <div className="relative" style={{ height: lanes * 32 }}>
                {bars.map((b, i) => (
                  <button
                    key={i}
                    type="button"
                    data-testid="timeline-bar"
                    onClick={() => props.onPick(b.nodeId)}
                    title={[
                      props.nameOf(b.nodeId),
                      `${b.status.toLowerCase()} · ${ms(b.durationMs)} · starts at +${ms(b.start)}`,
                      `${b.itemCount} ${b.itemCount === 1 ? 'item' : 'items'} out`,
                      b.error ?? '',
                    ]
                      .filter(Boolean)
                      .join('\n')}
                    className={cn(
                      'absolute h-7 min-w-1 truncate rounded-md border px-1.5 text-left font-mono text-[11px] hover:ring-2 hover:ring-ring/50',
                      styles[tone[b.status] ?? 'upcoming'],
                    )}
                    style={{
                      top: b.lane * 32,
                      left: `${(b.start / total) * 100}%`,
                      width: `${(b.durationMs / total) * 100}%`,
                    }}
                  >
                    {props.nameOf(b.nodeId)}
                  </button>
                ))}
              </div>
            </div>
          </>
        )}
      </DialogContent>
    </Dialog>
  )
}
