import { useQuery } from '@tanstack/react-query'
import { Link } from '@tanstack/react-router'
import { ChevronRight } from 'lucide-react'
import type { ReactNode } from 'react'

import { StatusBadge } from '@/components/status-badge'
import { styles, type ExecutionStatus as BadgeStatus } from '@/lib/status'
import { Button } from '@/components/ui/button'
import { Popover, PopoverContent, PopoverTrigger } from '@/components/ui/popover'
import { duration } from '@/lib/format'
import { executionQuery } from '@/lib/queries'
import { NAME_COL, clock, describe, type Block, type Item } from '@/lib/schedules'
import { cn } from '@/lib/utils'

export function Row({
  name,
  children,
  className,
}: {
  name: ReactNode
  children?: ReactNode
  className?: string
}) {
  return (
    <div className={cn('flex min-h-14 border-b last:border-b-0', className)}>
      <div
        className="sticky left-0 z-30 flex shrink-0 items-center border-r bg-card px-3 py-2"
        style={{ width: NAME_COL }}
      >
        {name}
      </div>
      <div className="relative flex-1">{children}</div>
    </div>
  )
}

const statusOf = (b: Block): BadgeStatus =>
  b.kind === 'run' ? (b.run.status.toLowerCase() as BadgeStatus) : b.kind

export function BlockView({ b, item, left, width }: { b: Block; item: Item; left: number; width: number }) {
  const status = statusOf(b)
  return (
    <Popover>
      <PopoverTrigger asChild>
        <button
          type="button"
          aria-label={`${item.name} ${status} ${clock(b.start)}`}
          className={cn(
            'absolute inset-y-2 z-10 min-w-16 overflow-hidden rounded-md border px-1.5 text-left font-mono text-[11px] leading-tight whitespace-nowrap hover:z-20 focus-visible:z-20',
            styles[status],
          )}
          style={{ left: `${left}%`, width: `${width}%` }}
        >
          {clock(b.start)}
        </button>
      </PopoverTrigger>
      <PopoverContent className="w-80">
        <BlockCard b={b} item={item} status={status} />
      </PopoverContent>
    </Popover>
  )
}

function BlockCard({ b, item, status }: { b: Block; item: Item; status: BadgeStatus }) {
  const run = b.kind === 'run' ? b.run : undefined
  // Mounted only while open, so the detail (for items out) loads on click.
  const detail = useQuery({ ...executionQuery(run?.id ?? ''), enabled: !!run }).data
  const last = detail?.nodes.reduce<(typeof detail.nodes)[number] | undefined>(
    (a, n) => (!a || n.startedAt > a.startedAt ? n : a),
    undefined,
  )
  const facts: [string, string][] = [
    [
      'Time',
      run?.finishedAt && clock(b.end) !== clock(b.start)
        ? `${clock(b.start)} to ${clock(b.end)}`
        : clock(b.start),
    ],
    ...(run
      ? ([
          ['Duration', duration(run)],
          ['Items out', last ? String(last.itemCount) : '—'],
        ] as [string, string][])
      : []),
    ['Trigger', describe(item)[0] ?? '—'],
  ]
  return (
    <div className="flex flex-col gap-3">
      <div className="flex items-start justify-between gap-2">
        <div className="min-w-0">
          <div className="truncate font-medium">{item.name}</div>
          <div className="text-xs text-muted-foreground">
            {b.kind === 'run'
              ? 'Cron run'
              : b.kind === 'missed'
                ? 'No run started for this fire'
                : 'Projected run'}
          </div>
        </div>
        <StatusBadge status={status} />
      </div>
      <dl className="divide-y rounded-lg border text-sm">
        {facts.map(([k, v]) => (
          <div key={k} className="flex justify-between gap-3 px-3 py-1.5">
            <dt className="text-muted-foreground">{k}</dt>
            <dd className="truncate">{v}</dd>
          </div>
        ))}
        {run?.error && (
          <div className="px-3 py-1.5">
            <dt className="text-muted-foreground">Error</dt>
            <dd className="line-clamp-3 font-mono text-xs text-destructive">{run.error}</dd>
          </div>
        )}
      </dl>
      {run && (
        <Button asChild>
          <Link to="/executions/$executionId" params={{ executionId: run.id }}>
            Open execution <ChevronRight />
          </Link>
        </Button>
      )}
    </div>
  )
}
