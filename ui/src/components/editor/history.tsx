import { useQuery } from '@tanstack/react-query'
import { ReactFlow, ReactFlowProvider, type Edge, type Node } from '@xyflow/react'
import { RotateCcw } from 'lucide-react'
import { useMemo, useState } from 'react'

import { Badge } from '@/components/ui/badge'
import { Button } from '@/components/ui/button'
import { Sheet, SheetContent, SheetDescription, SheetHeader, SheetTitle } from '@/components/ui/sheet'
import type { Definition, Workflow } from '@/lib/api'
import { relative } from '@/lib/format'
import { useRestoreVersion, versionQuery, versionsQuery } from '@/lib/queries'
import { useNow } from '@/lib/use-now'
import { cn } from '@/lib/utils'
import { diffDefinitions, type VersionDiff } from '@/lib/versions'

const show = (v: unknown) => (v === undefined ? '—' : JSON.stringify(v))

/** Saved versions of a workflow; picking one previews it against the current version. */
export function History({
  workflow,
  dirty,
  open,
  onOpenChange,
}: {
  workflow: Workflow
  dirty: boolean
  open: boolean
  onOpenChange: (open: boolean) => void
}) {
  const now = useNow()
  const [picked, setPicked] = useState<number>()
  const versions = useQuery({ ...versionsQuery(workflow.id), enabled: open }).data?.items ?? []
  const old = useQuery({ ...versionQuery(workflow.id, picked ?? 0), enabled: open && !!picked }).data
  const restore = useRestoreVersion(workflow.id)
  const diff = useMemo(
    () => old && diffDefinitions(workflow.definition, old.definition),
    [old, workflow.definition],
  )

  return (
    <Sheet open={open} onOpenChange={onOpenChange}>
      <SheetContent className="w-full gap-0 sm:max-w-xl">
        <SheetHeader>
          <SheetTitle>History</SheetTitle>
          <SheetDescription>Every save is kept. Restoring saves that version as a new one.</SheetDescription>
        </SheetHeader>
        <ul className="max-h-64 overflow-y-auto border-y px-2 py-1" aria-label="Versions">
          {versions.map((v) => {
            const current = v.version === workflow.version
            return (
              <li key={v.version}>
                <button
                  type="button"
                  aria-pressed={picked === v.version}
                  onClick={() => setPicked(v.version)}
                  className={cn(
                    'flex w-full items-center gap-3 rounded-md px-2 py-1.5 text-left hover:bg-muted',
                    picked === v.version && 'bg-muted',
                  )}
                >
                  <span className="w-10 font-mono text-xs">v{v.version}</span>
                  <span className="flex-1 truncate">
                    {relative(v.savedAt, now)}
                    {v.note && <span className="text-muted-foreground"> · {v.note}</span>}
                  </span>
                  <span className="text-xs text-muted-foreground">
                    {v.nodeCount} node{v.nodeCount === 1 ? '' : 's'}
                  </span>
                  {current && <Badge variant="secondary">current</Badge>}
                </button>
              </li>
            )
          })}
        </ul>
        {old && diff && (
          <div className="flex min-h-0 flex-1 flex-col gap-3 overflow-y-auto p-4">
            <ReactFlowProvider>
              <Preview def={old.definition} diff={diff} />
            </ReactFlowProvider>
            {old.version === workflow.version ? (
              <p className="text-muted-foreground">This is the current version.</p>
            ) : (
              <>
                <Changes version={old.version} diff={diff} />
                {dirty && (
                  <p className="text-warning">
                    Restoring replaces your unsaved edits on the canvas; Ctrl+Z brings them back.
                  </p>
                )}
                <Button
                  className="self-start"
                  disabled={restore.isPending}
                  onClick={() => restore.mutate(old.version, { onSuccess: () => onOpenChange(false) })}
                >
                  <RotateCcw /> Restore v{old.version}
                </Button>
              </>
            )}
          </div>
        )}
      </SheetContent>
    </Sheet>
  )
}

/** Read-only canvas of the picked version: green nodes come back on restore, amber ones change. */
function Preview({ def, diff }: { def: Definition; diff: VersionDiff }) {
  const added = new Set(diff.added.map((n) => n.id))
  const changed = new Set(diff.changed.map((c) => c.node.id))
  const nodes: Node[] = def.nodes.map((n) => ({
    id: n.id,
    position: { x: n.position?.x ?? 0, y: n.position?.y ?? 0 },
    data: { label: n.name },
    className: cn(
      'text-xs!',
      added.has(n.id) && 'ring-2! ring-success!',
      changed.has(n.id) && 'ring-2! ring-warning!',
    ),
  }))
  const edges: Edge[] = def.edges.map((e, i) => ({ id: String(i), source: e.source, target: e.target }))
  return (
    <div className="h-56 shrink-0 rounded-lg border" data-testid="version-preview">
      <ReactFlow
        nodes={nodes}
        edges={edges}
        fitView
        nodesDraggable={false}
        nodesConnectable={false}
        elementsSelectable={false}
        proOptions={{ hideAttribution: true }}
      />
    </div>
  )
}

function Changes({ version, diff }: { version: number; diff: VersionDiff }) {
  const { added, removed, changed, edges } = diff
  if (!added.length && !removed.length && !changed.length && !edges.added && !edges.removed)
    return <p className="text-muted-foreground">Same nodes and connections as now; only positions differ.</p>
  return (
    <div className="space-y-2">
      <p className="font-medium">Restoring v{version} would:</p>
      {added.length > 0 && (
        <p>
          <span className="text-success">Bring back</span> {added.map((n) => n.name).join(', ')}
        </p>
      )}
      {removed.length > 0 && (
        <p>
          <span className="text-destructive">Remove</span> {removed.map((n) => n.name).join(', ')}
        </p>
      )}
      {(edges.added > 0 || edges.removed > 0) && (
        <p className="text-muted-foreground">
          Connections: +{edges.added} −{edges.removed}
        </p>
      )}
      {changed.map(({ node, changes }) => (
        <div key={node.id}>
          <p>
            <span className="text-warning">Change</span> {node.name}
          </p>
          <ul className="mt-1 space-y-0.5 font-mono text-xs" aria-label={`Changes to ${node.name}`}>
            {changes.map((c) => (
              <li key={c.key} className="break-all">
                <span className="text-muted-foreground">{c.key}:</span> {show(c.from)}{' '}
                <span className="text-muted-foreground">→</span> {show(c.to)}
              </li>
            ))}
          </ul>
        </div>
      ))}
    </div>
  )
}
