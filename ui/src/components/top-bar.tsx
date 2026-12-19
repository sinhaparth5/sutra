import { Link, useNavigate, useRouterState } from '@tanstack/react-router'
import { Bell, ChevronRight, Plus } from 'lucide-react'
import { useEffect, useState } from 'react'

import { Button } from '@/components/ui/button'
import { SidebarTrigger } from '@/components/ui/sidebar'
import { useCrumb } from '@/lib/crumb'
import { findNav } from '@/lib/nav'
import { useCreateWorkflow } from '@/lib/queries'
import { useTelemetry, type Connection } from '@/lib/telemetry'
import { cn } from '@/lib/utils'

const pill: Record<Connection, { dot: string; label: string }> = {
  connecting: { dot: 'bg-muted-foreground animate-pulse', label: 'Connecting to engine' },
  live: { dot: 'bg-success', label: 'Live' },
  offline: { dot: 'bg-destructive animate-pulse', label: 'Disconnected, reconnecting' },
}

function useClock() {
  const [now, setNow] = useState(() => new Date())
  useEffect(() => {
    const id = setInterval(() => setNow(new Date()), 15_000)
    return () => clearInterval(id)
  }, [])
  return now
}

const fmt = new Intl.DateTimeFormat('en-US', {
  weekday: 'short',
  month: 'short',
  day: 'numeric',
  hour: 'numeric',
  minute: '2-digit',
})

export function TopBar() {
  const navigate = useNavigate()
  const create = useCreateWorkflow()
  const pathname = useRouterState({ select: (s) => s.location.pathname })
  const current = findNav(pathname)
  const crumb = useCrumb()
  const conn = pill[useTelemetry()]
  const parts = fmt.formatToParts(useClock())
  const part = (type: string) => parts.find((p) => p.type === type)?.value ?? ''
  const clock = `${part('weekday')}, ${part('month')} ${part('day')} · ${part('hour')}:${part('minute')} ${part('dayPeriod')}`

  return (
    <header className="flex h-16 shrink-0 items-center gap-2 px-4 pt-2 lg:px-8">
      <SidebarTrigger className="-ml-1 md:hidden" />
      <nav
        aria-label="Breadcrumb"
        className="flex h-10 min-w-0 items-center gap-1.5 rounded-full border px-4 text-sm text-muted-foreground"
      >
        {current && (
          <>
            <span>{current.group.label}</span>
            <ChevronRight className="size-3.5" />
            <Link to={current.item.to} className="font-medium text-foreground">
              {current.item.title}
            </Link>
          </>
        )}
        {crumb && (
          <>
            <ChevronRight className="size-3.5" />
            {crumb.onRename ? (
              <RenameInput key={crumb.title} title={crumb.title} onRename={crumb.onRename} />
            ) : (
              <span className="max-w-64 truncate font-medium text-foreground">{crumb.title}</span>
            )}
            {crumb.dirty && (
              <span title="Unsaved changes" className="size-1.5 rounded-full bg-warning">
                <span className="sr-only">Unsaved changes</span>
              </span>
            )}
          </>
        )}
      </nav>

      <div className="ml-auto flex items-center gap-2">
        <span
          role="status"
          title={conn.label}
          className="hidden h-10 items-center gap-2.5 rounded-full border pr-4 pl-1 text-sm sm:inline-flex"
        >
          <span className="relative grid size-8 place-items-center rounded-full bg-muted">
            <Bell className="size-4" />
            <span className={cn('absolute top-1.5 right-1.5 size-1.5 rounded-full', conn.dot)} />
          </span>
          <span className="sr-only">{conn.label}</span>
          <span className="tabular-nums">{clock}</span>
        </span>
        <Button
          size="lg"
          className="pr-1.5"
          disabled={create.isPending}
          onClick={() =>
            create.mutate(
              { version: 1, name: 'Untitled workflow', nodes: [], edges: [] },
              {
                onSuccess: (w) =>
                  void navigate({ to: '/workflows/$workflowId', params: { workflowId: w.id } }),
              },
            )
          }
        >
          New workflow
          <span className="grid size-8 place-items-center rounded-full bg-background text-foreground">
            <Plus />
          </span>
        </Button>
      </div>
    </header>
  )
}

/** Click to edit; Enter or leaving the field renames, Escape or an empty name puts the old one back. */
function RenameInput(props: { title: string; onRename: (title: string) => void }) {
  return (
    <input
      aria-label="Workflow name"
      title="Rename workflow"
      defaultValue={props.title}
      size={Math.max(props.title.length, 8)}
      maxLength={200}
      className="max-w-64 truncate rounded-md bg-transparent px-1 py-0.5 font-medium text-foreground outline-none hover:bg-muted focus:bg-muted focus-visible:ring-2 focus-visible:ring-ring"
      onBlur={(e) => {
        const v = e.currentTarget.value.trim()
        if (v && v !== props.title) props.onRename(v)
        else e.currentTarget.value = props.title
      }}
      onKeyDown={(e) => {
        if (e.key === 'Escape') e.currentTarget.value = props.title
        if (e.key === 'Enter' || e.key === 'Escape') e.currentTarget.blur()
      }}
    />
  )
}
