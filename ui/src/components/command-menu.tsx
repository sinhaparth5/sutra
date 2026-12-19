import { useQuery } from '@tanstack/react-query'
import { useNavigate } from '@tanstack/react-router'
import { History, LogOut, Plus, SunMoon, Upload, Workflow } from 'lucide-react'
import { useTheme } from 'next-themes'
import { useEffect, useRef } from 'react'
import { toast } from 'sonner'

import {
  Command,
  CommandDialog,
  CommandEmpty,
  CommandGroup,
  CommandInput,
  CommandItem,
  CommandList,
} from '@/components/ui/command'
import { api } from '@/lib/api'
import { usePageCommands } from '@/lib/commands'
import { nav } from '@/lib/nav'
import { useCreateWorkflow, workflowsQuery } from '@/lib/queries'
import { parseImport } from '@/lib/workflows'

export function CommandMenu({
  open,
  onOpenChange,
}: {
  open: boolean
  onOpenChange: (open: boolean) => void
}) {
  const navigate = useNavigate()
  const { resolvedTheme, setTheme } = useTheme()
  const create = useCreateWorkflow()
  const file = useRef<HTMLInputElement>(null)
  const page = usePageCommands()
  // Fetched only while open; both come from (and refresh) the shared query cache.
  const workflows = useQuery({ ...workflowsQuery(), enabled: open }).data?.items ?? []
  const executions =
    useQuery({
      queryKey: ['executions', 'palette'],
      queryFn: () => api.executions({ limit: 10 }),
      enabled: open,
    }).data?.items ?? []
  const names = new Map(workflows.map((w) => [w.id, w.name]))

  useEffect(() => {
    const onKey = (e: KeyboardEvent) => {
      if (e.key.toLowerCase() === 'k' && (e.metaKey || e.ctrlKey)) {
        e.preventDefault()
        onOpenChange(!open)
      }
    }
    window.addEventListener('keydown', onKey)
    return () => window.removeEventListener('keydown', onKey)
  }, [open, onOpenChange])

  const go = (f: () => unknown) => () => {
    onOpenChange(false)
    f()
  }
  const openWorkflow = (workflowId: string) =>
    navigate({ to: '/workflows/$workflowId', params: { workflowId } })
  const importFile = async (f: File | undefined) => {
    if (!f) return
    try {
      const w = await create.mutateAsync(parseImport(await f.text()))
      toast.success(`Imported ${w.name}`)
      void openWorkflow(w.id)
    } catch (e) {
      if (e instanceof SyntaxError || (e instanceof Error && e.message === 'not a sutra workflow'))
        toast.error(`${f.name} is not a sutra workflow`)
    }
  }
  const groups = [...new Set(page.map((c) => c.group))]

  return (
    <>
      <input
        ref={file}
        type="file"
        accept="application/json,.json"
        hidden
        onChange={(e) => void importFile(e.target.files?.[0]).then(() => (e.target.value = ''))}
      />
      <CommandDialog open={open} onOpenChange={onOpenChange}>
        {/* cmdk parts need a <Command> root for their store; CommandDialog doesn't add one. */}
        <Command>
          <CommandInput placeholder="Search workflows, pages and actions…" />
          <CommandList>
            <CommandEmpty>No results.</CommandEmpty>
            {groups.map((g) => (
              <CommandGroup key={g} heading={g}>
                {page
                  .filter((c) => c.group === g)
                  .map((c) => (
                    <CommandItem key={c.id} value={`${g} ${c.label}`} onSelect={go(c.run)}>
                      {c.icon && <c.icon />}
                      {c.label}
                    </CommandItem>
                  ))}
              </CommandGroup>
            ))}
            {workflows.length > 0 && (
              <CommandGroup heading="Workflows">
                {workflows.map((w) => (
                  <CommandItem
                    key={w.id}
                    value={`workflow ${w.name} ${w.id}`}
                    onSelect={go(() => openWorkflow(w.id))}
                  >
                    <Workflow />
                    {w.name}
                  </CommandItem>
                ))}
              </CommandGroup>
            )}
            {executions.length > 0 && (
              <CommandGroup heading="Recent executions">
                {executions.map((x) => {
                  const wf = (x.workflowId && names.get(x.workflowId)) || 'CLI run'
                  return (
                    <CommandItem
                      key={x.id}
                      value={`execution ${x.id} ${wf}`}
                      onSelect={go(() =>
                        navigate({ to: '/executions/$executionId', params: { executionId: x.id } }),
                      )}
                    >
                      <History />
                      <span className="font-mono text-xs">…{x.id.slice(-6)}</span>
                      <span className="truncate">{wf}</span>
                      <span className="ml-auto rounded-full bg-background/70 px-2 py-0.5 font-mono text-[10px] text-foreground uppercase">
                        {x.status.toLowerCase()}
                      </span>
                    </CommandItem>
                  )
                })}
              </CommandGroup>
            )}
            {nav.map((group) => (
              <CommandGroup key={group.label} heading={group.label}>
                {group.items.map((item) => (
                  <CommandItem key={item.to} onSelect={go(() => navigate({ to: item.to }))}>
                    <item.icon />
                    {item.title}
                  </CommandItem>
                ))}
              </CommandGroup>
            ))}
            <CommandGroup heading="Actions">
              <CommandItem
                onSelect={go(() =>
                  create.mutate(
                    { version: 1, name: 'Untitled workflow', nodes: [], edges: [] },
                    { onSuccess: (w) => void openWorkflow(w.id) },
                  ),
                )}
              >
                <Plus /> New workflow
              </CommandItem>
              <CommandItem
                onSelect={() => {
                  onOpenChange(false)
                  file.current?.click()
                }}
              >
                <Upload /> Import JSON
              </CommandItem>
              <CommandItem onSelect={go(() => setTheme(resolvedTheme === 'dark' ? 'light' : 'dark'))}>
                <SunMoon /> Toggle theme
              </CommandItem>
              <CommandItem onSelect={go(() => void api.logout().finally(() => location.assign('/login')))}>
                <LogOut /> Log out
              </CommandItem>
            </CommandGroup>
          </CommandList>
          <div className="flex items-center gap-4 border-t px-5 py-2.5 text-xs text-muted-foreground">
            <Hint keys={['↑', '↓']}>to move</Hint>
            <Hint keys={['↵']}>to open</Hint>
            <Hint keys={['esc']}>to close</Hint>
          </div>
        </Command>
      </CommandDialog>
    </>
  )
}

function Hint(props: { keys: string[]; children: string }) {
  return (
    <span className="flex items-center gap-1.5">
      {props.keys.map((k) => (
        <kbd
          key={k}
          className="grid h-5 min-w-5 place-items-center rounded-md border bg-muted px-1 font-mono text-[10px]"
        >
          {k}
        </kbd>
      ))}
      {props.children}
    </span>
  )
}
