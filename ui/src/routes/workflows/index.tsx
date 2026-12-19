import { useQueryClient } from '@tanstack/react-query'
import { createFileRoute, Link, useNavigate } from '@tanstack/react-router'
import {
  ArrowDown,
  ArrowUp,
  Copy,
  Download,
  LayoutGrid,
  LayoutTemplate,
  MoreHorizontal,
  Plus,
  Search,
  Table2,
  Trash2,
  Upload,
} from 'lucide-react'
import { useRef, useState, type DragEvent } from 'react'
import { toast } from 'sonner'

import { Page } from '@/components/page'
import { StatusBadge, type ExecutionStatus as BadgeStatus } from '@/components/status-badge'
import { Badge } from '@/components/ui/badge'
import { Button } from '@/components/ui/button'
import {
  Dialog,
  DialogClose,
  DialogContent,
  DialogDescription,
  DialogFooter,
  DialogHeader,
  DialogTitle,
} from '@/components/ui/dialog'
import {
  DropdownMenu,
  DropdownMenuContent,
  DropdownMenuItem,
  DropdownMenuSeparator,
  DropdownMenuTrigger,
} from '@/components/ui/dropdown-menu'
import { Input } from '@/components/ui/input'
import { Switch } from '@/components/ui/switch'
import { TemplateGallery } from '@/components/template-gallery'
import { Table, TableBody, TableCell, TableHead, TableHeader, TableRow } from '@/components/ui/table'
import { ToggleGroup, ToggleGroupItem } from '@/components/ui/toggle-group'
import type { WorkflowListItem } from '@/lib/api'
import { relative } from '@/lib/format'
import {
  useCreateWorkflow,
  useDeleteWorkflow,
  useSetActive,
  useWorkflows,
  workflowQuery,
  workflowsQuery,
} from '@/lib/queries'
import { useNow } from '@/lib/use-now'
import { applyView, parseImport, triggerLabel, type Filters, type Sort, type SortKey } from '@/lib/workflows'

import blocks from '@/assets/illustrations/iso-workflow.svg?raw'
import voidArt from '@/assets/illustrations/iso-empty.svg?raw'
import { EmptyState } from '@/components/illustration'

type View = 'cards' | 'table'

export const Route = createFileRoute('/workflows/')({
  validateSearch: (s: Record<string, unknown>): { view?: View } =>
    s.view === 'table' ? { view: 'table' } : {},
  loader: ({ context }) => context.queryClient.ensureQueryData(workflowsQuery()),
  head: () => ({ meta: [{ title: 'Workflows · sutra' }] }),
  component: WorkflowsPage,
})

const select =
  'h-8 rounded-lg border border-input bg-background px-2 text-sm text-foreground outline-none focus-visible:ring-[3px] focus-visible:ring-ring/50'

function WorkflowsPage() {
  const { view = 'cards' } = Route.useSearch()
  const navigate = useNavigate({ from: Route.fullPath })
  const qc = useQueryClient()
  const now = useNow()
  const { data } = useWorkflows()
  const create = useCreateWorkflow()
  const [filters, setFilters] = useState<Filters>({ q: '', status: '', trigger: '', active: '' })
  const [sort, setSort] = useState<Sort>({ key: 'updatedAt', desc: true })
  const [deleting, setDeleting] = useState<{ w?: WorkflowListItem; open: boolean }>({ open: false })
  const [dragging, setDragging] = useState(false)
  const file = useRef<HTMLInputElement>(null)
  const [gallery, setGallery] = useState(false)
  const open = (w: { id: string }) =>
    void navigate({ to: '/workflows/$workflowId', params: { workflowId: w.id } })

  const all = data?.items ?? []
  const rows = applyView(all, filters, sort)
  const set = (patch: Partial<Filters>) => setFilters((f) => ({ ...f, ...patch }))

  const definitionOf = async (w: WorkflowListItem) => (await qc.fetchQuery(workflowQuery(w.id))).definition
  const actions = {
    duplicate: async (w: WorkflowListItem) =>
      create.mutate({ ...(await definitionOf(w)), name: `${w.name} (copy)` }),
    export: async (w: WorkflowListItem) => {
      const a = document.createElement('a')
      a.href = URL.createObjectURL(
        new Blob([JSON.stringify(await definitionOf(w), null, 2)], { type: 'application/json' }),
      )
      a.download = `${w.name.replace(/[^\w.-]+/g, '-')}.json`
      a.click()
      URL.revokeObjectURL(a.href)
    },
    delete: (w: WorkflowListItem) => setDeleting({ w, open: true }),
  }

  const importFiles = async (files: FileList | null) => {
    for (const f of files ?? []) {
      try {
        const w = await create.mutateAsync(parseImport(await f.text()))
        toast.success(`Imported ${w.name}`)
      } catch (e) {
        if (e instanceof SyntaxError || (e instanceof Error && e.message === 'not a sutra workflow'))
          toast.error(`${f.name} is not a sutra workflow`)
      }
    }
  }
  const onDrop = (e: DragEvent) => {
    e.preventDefault()
    setDragging(false)
    void importFiles(e.dataTransfer.files)
  }

  return (
    <div
      className="relative min-h-full"
      onDragOver={(e) => {
        if (!e.dataTransfer.types.includes('Files')) return
        e.preventDefault()
        setDragging(true)
      }}
      onDragLeave={(e) => e.currentTarget === e.target && setDragging(false)}
      onDrop={onDrop}
    >
      {dragging && (
        <div className="pointer-events-none absolute inset-4 z-10 grid place-items-center rounded-xl border-2 border-dashed border-primary bg-background/80">
          <span className="label-mono">Drop workflow JSON to import</span>
        </div>
      )}
      <Page
        title="Workflows"
        description={`${all.length} workflows · ${all.filter((w) => w.active).length} active`}
      >
        <div className="flex flex-wrap items-center gap-2">
          <div className="relative">
            <Search className="pointer-events-none absolute top-1/2 left-2.5 size-4 -translate-y-1/2 text-muted-foreground" />
            <Input
              value={filters.q}
              onChange={(e) => set({ q: e.target.value })}
              placeholder="Search by name"
              aria-label="Search workflows"
              className="h-8 w-56 pl-8"
            />
          </div>
          <select
            aria-label="Last run status"
            className={select}
            value={filters.status}
            onChange={(e) => set({ status: e.target.value as Filters['status'] })}
          >
            <option value="">Any status</option>
            {['SUCCESS', 'FAILED', 'RUNNING', 'QUEUED', 'CANCELED', 'INTERRUPTED'].map((s) => (
              <option key={s} value={s}>
                {s.toLowerCase()}
              </option>
            ))}
            <option value="never">never run</option>
          </select>
          <select
            aria-label="Trigger"
            className={select}
            value={filters.trigger}
            onChange={(e) => set({ trigger: e.target.value })}
          >
            <option value="">Any trigger</option>
            {['manualTrigger', 'scheduleTrigger', 'webhookTrigger', 'formTrigger'].map((t) => (
              <option key={t} value={t}>
                {triggerLabel(t)}
              </option>
            ))}
          </select>
          <select
            aria-label="Active"
            className={select}
            value={filters.active}
            onChange={(e) => set({ active: e.target.value as Filters['active'] })}
          >
            <option value="">Active or not</option>
            <option value="on">Active</option>
            <option value="off">Inactive</option>
          </select>

          <div className="ml-auto flex items-center gap-2">
            <ToggleGroup
              type="single"
              variant="outline"
              size="sm"
              spacing={0}
              value={view}
              onValueChange={(v) => v && navigate({ search: v === 'table' ? { view: 'table' } : {} })}
            >
              <ToggleGroupItem value="cards" aria-label="Cards">
                <LayoutGrid /> Cards
              </ToggleGroupItem>
              <ToggleGroupItem value="table" aria-label="Table">
                <Table2 /> Table
              </ToggleGroupItem>
            </ToggleGroup>
            <input
              ref={file}
              type="file"
              accept="application/json,.json"
              multiple
              hidden
              onChange={(e) => void importFiles(e.target.files).then(() => (e.target.value = ''))}
            />
            <Button variant="outline" size="sm" onClick={() => setGallery(true)}>
              <LayoutTemplate /> Templates
            </Button>
            <Button variant="outline" size="sm" onClick={() => file.current?.click()}>
              <Upload /> Import
            </Button>
          </div>
        </div>

        {!all.length ? (
          <EmptyState
            svg={blocks}
            title="Build your first workflow"
            action={
              <>
                <Button
                  disabled={create.isPending}
                  onClick={() =>
                    create.mutate(
                      { version: 1, name: 'Untitled workflow', nodes: [], edges: [] },
                      { onSuccess: open },
                    )
                  }
                >
                  <Plus /> New workflow
                </Button>
                <Button variant="outline" onClick={() => setGallery(true)}>
                  <LayoutTemplate /> Start from a template
                </Button>
                <Button variant="outline" onClick={() => file.current?.click()}>
                  <Upload /> Import JSON
                </Button>
              </>
            }
          >
            Chain a trigger (webhook, schedule or manual) to the nodes that do the work. You can also drop an
            exported workflow file anywhere on this page.
          </EmptyState>
        ) : view === 'cards' ? (
          <div className="grid gap-4 sm:grid-cols-2 xl:grid-cols-3">
            {rows.map((w) => (
              <WorkflowCard key={w.id} w={w} now={now} actions={actions} />
            ))}
          </div>
        ) : (
          <WorkflowTable rows={rows} now={now} sort={sort} setSort={setSort} actions={actions} />
        )}
        {!!all.length && !rows.length && (
          <EmptyState svg={voidArt} title="No workflows match these filters">
            Try another name or clear the filters.
          </EmptyState>
        )}
      </Page>

      <TemplateGallery
        open={gallery}
        onOpenChange={setGallery}
        onPick={(t) => create.mutate(t.workflow, { onSuccess: open })}
      />

      <Dialog open={deleting.open} onOpenChange={(open) => setDeleting((d) => ({ ...d, open }))}>
        <DialogContent>
          <DialogHeader>
            <DialogTitle>Delete {deleting.w?.name}?</DialogTitle>
            <DialogDescription>
              The workflow and its schedules and webhooks are removed. Past executions stay in the log.
            </DialogDescription>
          </DialogHeader>
          <DeleteFooter w={deleting.w} done={() => setDeleting((d) => ({ ...d, open: false }))} />
        </DialogContent>
      </Dialog>
    </div>
  )
}

function DeleteFooter({ w, done }: { w?: WorkflowListItem; done: () => void }) {
  const del = useDeleteWorkflow()
  return (
    <DialogFooter>
      <DialogClose asChild>
        <Button variant="outline">Cancel</Button>
      </DialogClose>
      <Button
        variant="destructive"
        disabled={!w || del.isPending}
        onClick={() => w && del.mutate(w.id, { onSuccess: done })}
      >
        Delete
      </Button>
    </DialogFooter>
  )
}

type Actions = Record<'duplicate' | 'export' | 'delete', (w: WorkflowListItem) => unknown>

function ActiveSwitch({ w }: { w: WorkflowListItem }) {
  const setActive = useSetActive()
  return (
    <Switch
      checked={w.active}
      aria-label={w.active ? `Deactivate ${w.name}` : `Activate ${w.name}`}
      onCheckedChange={(active) => setActive.mutate({ id: w.id, active })}
    />
  )
}

function Menu({ w, actions }: { w: WorkflowListItem; actions: Actions }) {
  return (
    <DropdownMenu>
      <DropdownMenuTrigger asChild>
        <Button variant="ghost" size="icon-sm" aria-label={`Actions for ${w.name}`}>
          <MoreHorizontal />
        </Button>
      </DropdownMenuTrigger>
      <DropdownMenuContent align="end">
        <DropdownMenuItem onSelect={() => void actions.duplicate(w)}>
          <Copy /> Duplicate
        </DropdownMenuItem>
        <DropdownMenuItem onSelect={() => void actions.export(w)}>
          <Download /> Export JSON
        </DropdownMenuItem>
        <DropdownMenuSeparator />
        <DropdownMenuItem variant="destructive" onSelect={() => actions.delete(w)}>
          <Trash2 /> Delete
        </DropdownMenuItem>
      </DropdownMenuContent>
    </DropdownMenu>
  )
}

const Triggers = ({ w }: { w: WorkflowListItem }) =>
  w.triggers.length ? (
    w.triggers.map((t) => (
      <Badge key={t} variant="outline" className="font-mono text-[11px] uppercase">
        {triggerLabel(t)}
      </Badge>
    ))
  ) : (
    <span className="text-xs text-muted-foreground">No trigger</span>
  )

function LastRun({ w, now }: { w: WorkflowListItem; now: number }) {
  if (!w.lastExecution) return <span className="text-xs text-muted-foreground">Never run</span>
  return (
    <span className="flex items-center gap-2">
      <StatusBadge status={w.lastExecution.status.toLowerCase() as BadgeStatus} />
      <span className="text-xs text-muted-foreground" title={w.lastExecution.startedAt}>
        {relative(w.lastExecution.startedAt, now)}
      </span>
    </span>
  )
}

function WorkflowCard({ w, now, actions }: { w: WorkflowListItem; now: number; actions: Actions }) {
  return (
    <div className="flex flex-col gap-4 rounded-3xl bg-card ring-1 ring-foreground/5 p-4">
      <div className="flex items-start justify-between gap-2">
        <Link
          to="/workflows/$workflowId"
          params={{ workflowId: w.id }}
          className="truncate font-medium hover:underline"
        >
          {w.name}
        </Link>
        <div className="flex shrink-0 items-center gap-1">
          <ActiveSwitch w={w} />
          <Menu w={w} actions={actions} />
        </div>
      </div>
      <div className="flex flex-wrap gap-1.5">
        <Triggers w={w} />
      </div>
      <div className="mt-auto flex h-9 items-end justify-between border-t">
        <LastRun w={w} now={now} />
        <span className="font-mono text-xs text-muted-foreground">
          {w.nodeCount} {w.nodeCount === 1 ? 'node' : 'nodes'}
        </span>
      </div>
    </div>
  )
}

function WorkflowTable(props: {
  rows: WorkflowListItem[]
  now: number
  sort: Sort
  setSort: (s: Sort) => void
  actions: Actions
}) {
  const { sort } = props
  // A plain function, not a component: called inline so React never remounts the header.
  const head = (k: SortKey, children: string, className?: string) => (
    <TableHead
      className={className}
      aria-sort={sort.key === k ? (sort.desc ? 'descending' : 'ascending') : undefined}
    >
      <button
        className="inline-flex items-center gap-1 hover:text-foreground"
        onClick={() => props.setSort({ key: k, desc: sort.key === k ? !sort.desc : k !== 'name' })}
      >
        {children}
        {sort.key === k && (sort.desc ? <ArrowDown className="size-3" /> : <ArrowUp className="size-3" />)}
      </button>
    </TableHead>
  )
  return (
    <section className="rounded-3xl bg-card ring-1 ring-foreground/5">
      <Table>
        <TableHeader>
          <TableRow>
            {head('name', 'Name', 'pl-4')}
            <TableHead>Trigger</TableHead>
            <TableHead>Active</TableHead>
            {head('lastRun', 'Last run')}
            {head('nodeCount', 'Nodes')}
            {head('updatedAt', 'Updated')}
            <TableHead className="pr-4" />
          </TableRow>
        </TableHeader>
        <TableBody>
          {props.rows.map((w) => (
            <TableRow key={w.id}>
              <TableCell className="pl-4">
                <Link to="/workflows/$workflowId" params={{ workflowId: w.id }} className="hover:underline">
                  {w.name}
                </Link>
              </TableCell>
              <TableCell>
                <span className="flex gap-1">
                  <Triggers w={w} />
                </span>
              </TableCell>
              <TableCell>
                <ActiveSwitch w={w} />
              </TableCell>
              <TableCell>
                <LastRun w={w} now={props.now} />
              </TableCell>
              <TableCell className="font-mono text-xs">{w.nodeCount}</TableCell>
              <TableCell className="text-muted-foreground" title={w.updatedAt}>
                {relative(w.updatedAt, props.now)}
              </TableCell>
              <TableCell className="pr-4 text-right">
                <Menu w={w} actions={props.actions} />
              </TableCell>
            </TableRow>
          ))}
        </TableBody>
      </Table>
    </section>
  )
}
