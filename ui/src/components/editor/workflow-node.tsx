import {
  BaseEdge,
  EdgeLabelRenderer,
  getBezierPath,
  Handle,
  Position,
  useNodeConnections,
  useUpdateNodeInternals,
  type EdgeProps,
  type NodeProps,
} from '@xyflow/react'
import { Pin } from 'lucide-react'
import { createElement, memo, useContext, useEffect, useRef } from 'react'

import {
  inputsOf,
  labelOf,
  outputsOf,
  PinsContext,
  TypesContext,
  type FlowEdge,
  type FlowNode,
} from '@/lib/graph'
import { nodeIcon } from '@/lib/node-icons'
import { cn } from '@/lib/utils'

const ring: Record<string, string> = {
  RUNNING: 'ring-2 ring-primary animate-pulse',
  SUCCESS: 'ring-2 ring-success',
  FAILED: 'ring-2 ring-destructive',
  CANCELED: 'ring-2 ring-muted-foreground',
  SKIPPED: 'opacity-60',
}

const handle = '!size-2.5 !border-2 !border-card !bg-muted-foreground'

export const WorkflowNode = memo(function WorkflowNode({ id, data, selected }: NodeProps<FlowNode>) {
  const { def, run } = data
  const type = useContext(TypesContext).get(def.type)
  const pinned = useContext(PinsContext).has(id)
  const outs = useNodeConnections({ handleType: 'source' })
  const ins = useNodeConnections({ handleType: 'target' })
  const outputs = outputsOf(
    def,
    type,
    outs.map((c) => c.sourceHandle ?? 'main'),
  )
  const inputs = inputsOf(
    type,
    ins.map((c) => Number(c.targetHandle ?? 0)),
  )
  // Handles come and go with parameters (switch rules, merge inputs); xyflow must re-measure them.
  // Not on mount: xyflow measures new nodes itself, and an extra pass there spoils the initial fitView.
  const update = useUpdateNodeInternals()
  const shape = `${inputs}|${outputs.join()}`
  const measured = useRef(shape)
  useEffect(() => {
    if (shape === measured.current) return
    measured.current = shape
    update(id)
  }, [update, id, shape])

  const labelled = outputs.length > 1 || outputs[0] !== 'main'
  return (
    <div
      data-run={run?.status}
      title={run?.error ?? undefined}
      className={cn(
        'relative w-56 rounded-lg border bg-card text-card-foreground shadow-sm transition-shadow',
        selected && 'border-foreground/40 shadow-md',
        def.disabled && 'opacity-50',
        run && ring[run.status],
      )}
    >
      <div className="flex items-center gap-2.5 p-2.5">
        <span
          className={cn(
            'grid size-9 shrink-0 place-items-center rounded-md',
            type?.trigger ? 'bg-primary text-primary-foreground' : 'bg-muted text-foreground',
          )}
        >
          {createElement(nodeIcon(def.type), { className: 'size-4' })}
        </span>
        <div className="min-w-0 flex-1">
          <div className={cn('truncate text-sm font-medium', def.disabled && 'line-through')}>{def.name}</div>
          <div className="truncate font-mono text-[11px] text-muted-foreground">
            {labelOf(def.type)}
            {def.disabled && ' · disabled'}
          </div>
        </div>
        {pinned && (
          <Pin className="size-3.5 shrink-0 text-primary" role="img" aria-label="Pinned data">
            <title>Pinned data: manual runs use it instead of running this node</title>
          </Pin>
        )}
      </div>
      {type?.trigger && (
        <span className="absolute -top-2.5 left-2 rounded border bg-card px-1 font-mono text-[10px] uppercase tracking-wide text-muted-foreground">
          Trigger
        </span>
      )}
      {run?.durationMs !== undefined && (
        <span className="absolute -top-2.5 right-2 rounded border bg-card px-1 font-mono text-[10px] text-muted-foreground">
          {run.durationMs} ms
        </span>
      )}

      {Array.from({ length: inputs }, (_, i) => (
        <Handle
          key={i}
          id={String(i)}
          type="target"
          position={Position.Left}
          className={handle}
          style={{ top: `${((i + 1) / (inputs + 1)) * 100}%` }}
        />
      ))}
      {labelled ? (
        <div className="border-t py-1">
          {outputs.map((p) => (
            <div key={p} className="relative h-5 pr-3 text-right font-mono text-[10px] text-muted-foreground">
              {p}
              <Handle
                id={p}
                type="source"
                position={Position.Right}
                className={cn(handle, p === 'error' && '!bg-destructive')}
              />
            </div>
          ))}
        </div>
      ) : (
        outputs.map((p) => (
          <Handle key={p} id={p} type="source" position={Position.Right} className={handle} />
        ))
      )}
    </div>
  )
})

export function WorkflowEdge({ data, ...p }: EdgeProps<FlowEdge>) {
  const [path, x, y] = getBezierPath(p)
  return (
    <>
      <BaseEdge path={path} markerEnd={p.markerEnd} style={p.style} interactionWidth={16} />
      {data?.count !== undefined && (
        <EdgeLabelRenderer>
          <span
            className="nodrag nopan absolute rounded-full border bg-card px-1.5 font-mono text-[10px] text-muted-foreground"
            style={{ transform: `translate(-50%, -50%) translate(${x}px, ${y}px)` }}
          >
            {data.count} {data.count === 1 ? 'item' : 'items'}
          </span>
        </EdgeLabelRenderer>
      )}
    </>
  )
}
