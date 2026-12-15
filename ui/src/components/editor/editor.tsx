import '@xyflow/react/style.css'

import { useBlocker } from '@tanstack/react-router'
import {
  Background,
  BackgroundVariant,
  Controls,
  MiniMap,
  Panel,
  ReactFlow,
  ReactFlowProvider,
  useEdgesState,
  useNodesState,
  useReactFlow,
  type Connection,
  type OnConnectEnd,
  type XYPosition,
} from '@xyflow/react'
import { Plus, Save } from 'lucide-react'
import { useEffect, useMemo, useRef, useState } from 'react'

import { NodePalette } from '@/components/editor/node-palette'
import { WorkflowEdge, WorkflowNode } from '@/components/editor/workflow-node'
import { Button } from '@/components/ui/button'
import type { NodeType, Workflow } from '@/lib/api'
import { setCrumb } from '@/lib/crumb'
import {
  connectError,
  DRAG_TYPE,
  flowEdge,
  newNode,
  outputsOf,
  toDefinition,
  toFlow,
  TypesContext,
  type FlowEdge,
  type FlowNode,
} from '@/lib/graph'
import { useSaveWorkflow } from '@/lib/queries'

const nodeTypes = { sutra: WorkflowNode }
const edgeTypes = { sutra: WorkflowEdge }
const GRID = 20

/** The definition as the canvas would save it, for the dirty check. */
const snapshot = (w: Workflow) => {
  const f = toFlow(w.definition)
  return { ...f, json: JSON.stringify(toDefinition(w.definition, f.nodes, f.edges)) }
}

export function Editor(props: { workflow: Workflow; types: NodeType[] }) {
  return (
    <ReactFlowProvider>
      <Canvas {...props} />
    </ReactFlowProvider>
  )
}

function Canvas({ workflow, types }: { workflow: Workflow; types: NodeType[] }) {
  const typeMap = useMemo(() => new Map(types.map((t) => [t.type, t])), [types])
  const [initial] = useState(() => snapshot(workflow))
  const [nodes, setNodes, onNodesChange] = useNodesState<FlowNode>(initial.nodes)
  const [edges, setEdges, onEdgesChange] = useEdgesState<FlowEdge>(initial.edges)
  const [saved, setSaved] = useState({ version: workflow.version, json: initial.json })
  const [palette, setPalette] = useState(false)
  const [tip, setTip] = useState<{ x: number; y: number; text: string }>()
  const wrapper = useRef<HTMLDivElement>(null)
  const { screenToFlowPosition } = useReactFlow()
  const save = useSaveWorkflow(workflow.id)

  const current = useMemo(
    () => toDefinition(workflow.definition, nodes, edges),
    [workflow.definition, nodes, edges],
  )
  const json = JSON.stringify(current)
  const dirty = json !== saved.json

  // A newer server copy (our own save, or "Load theirs" after a 409): adopt it, reseeding the canvas
  // only when it differs from what is on screen so selection survives our own saves.
  if (workflow.version !== saved.version) {
    const next = snapshot(workflow)
    setSaved({ version: workflow.version, json: next.json })
    if (next.json !== json) {
      const sel = new Set(nodes.filter((n) => n.selected).map((n) => n.id))
      setNodes(next.nodes.map((n) => ({ ...n, selected: sel.has(n.id) })))
      setEdges(next.edges)
    }
  }

  useEffect(() => setCrumb({ title: current.name, dirty }), [current.name, dirty])
  useEffect(() => () => setCrumb(null), [])
  useBlocker({
    shouldBlockFn: () => !confirm('Discard unsaved changes to this workflow?'),
    enableBeforeUnload: dirty,
    disabled: !dirty,
  })

  useEffect(() => {
    if (!tip) return
    const t = setTimeout(() => setTip(undefined), 2500)
    return () => clearTimeout(t)
  }, [tip])

  const onConnect = (c: Connection) =>
    setEdges((es) =>
      connectError(c, es)
        ? es
        : [
            ...es,
            flowEdge({
              source: c.source,
              sourcePort: c.sourceHandle ?? 'main',
              target: c.target,
              targetPort: Number(c.targetHandle ?? 0),
            }),
          ],
    )

  // xyflow already refused the drop via isValidConnection; say why next to the cursor.
  const onConnectEnd: OnConnectEnd = (event, s) => {
    if (s.isValid !== false || !s.fromNode || !s.toNode || !s.fromHandle || !s.toHandle) return
    const [from, to] =
      s.fromHandle.type === 'source' ? [s.fromHandle, s.toHandle] : [s.toHandle, s.fromHandle]
    const text = connectError(
      { source: from.nodeId, sourceHandle: from.id, target: to.nodeId, targetHandle: to.id },
      edges,
    )
    const { clientX: x, clientY: y } = 'changedTouches' in event ? event.changedTouches[0]! : event
    if (text) setTip({ x, y, text })
  }

  /** Adds at `at`, or right of the single selected node and wired to it, or mid-viewport. */
  const add = (type: string, at?: XYPosition) => {
    const sel = nodes.filter((n) => n.selected)
    const from = !at && sel.length === 1 ? sel[0] : undefined
    let pos = at
    if (!pos && from) pos = { x: from.position.x + 300, y: from.position.y }
    if (!pos) {
      const r = wrapper.current!.getBoundingClientRect()
      pos = screenToFlowPosition({ x: r.x + r.width / 2 - 112, y: r.y + r.height / 2 - 30 })
    }
    pos = { x: Math.round(pos.x / GRID) * GRID, y: Math.round(pos.y / GRID) * GRID }
    const n = newNode(
      type,
      nodes.map((x) => x.data.def.name),
      pos,
    )
    setNodes((ns) => [
      ...ns.map((x) => (x.selected ? { ...x, selected: false } : x)),
      { ...n, selected: true },
    ])
    const port = from && outputsOf(from.data.def, typeMap.get(from.data.def.type))[0]
    if (from && port && typeMap.get(type)?.inputs !== 0)
      setEdges((es) => [...es, flowEdge({ source: from.id, sourcePort: port, target: n.id, targetPort: 0 })])
  }

  return (
    <TypesContext value={typeMap}>
      <div
        ref={wrapper}
        className="relative h-[calc(100svh-3.5rem)]"
        onDragOver={(e) => {
          if (!e.dataTransfer.types.includes(DRAG_TYPE)) return
          e.preventDefault()
          e.dataTransfer.dropEffect = 'move'
        }}
        onDrop={(e) => {
          const type = e.dataTransfer.getData(DRAG_TYPE)
          if (!type) return
          e.preventDefault()
          add(type, screenToFlowPosition({ x: e.clientX - 112, y: e.clientY - 30 }))
        }}
      >
        <ReactFlow
          nodes={nodes}
          edges={edges}
          nodeTypes={nodeTypes}
          edgeTypes={edgeTypes}
          onNodesChange={onNodesChange}
          onEdgesChange={onEdgesChange}
          onConnect={onConnect}
          onConnectEnd={onConnectEnd}
          isValidConnection={(c) => !connectError(c, edges)}
          snapToGrid
          snapGrid={[GRID, GRID]}
          fitView
          fitViewOptions={{ maxZoom: 1 }}
          minZoom={0.1}
          className="bg-background"
        >
          <Background variant={BackgroundVariant.Dots} gap={GRID} size={1.2} />
          <Controls showInteractive={false} />
          <MiniMap pannable zoomable className="!rounded-lg !border" />
          <Panel position="top-left" className="flex items-center gap-2">
            <Button variant="outline" onClick={() => setPalette((p) => !p)}>
              <Plus />
              Add node
            </Button>
            <Button
              disabled={!dirty || save.isPending}
              onClick={() => save.mutate({ version: workflow.version, definition: current })}
            >
              <Save />
              {save.isPending ? 'Saving…' : dirty ? 'Save' : 'Saved'}
            </Button>
          </Panel>
          {palette && (
            <Panel position="top-right">
              <NodePalette types={types} onPick={(t) => add(t)} onClose={() => setPalette(false)} />
            </Panel>
          )}
        </ReactFlow>
        {nodes.length === 0 && !palette && (
          <div className="pointer-events-none absolute inset-0 grid place-items-center">
            <div className="pointer-events-auto flex flex-col items-center gap-3 rounded-xl border border-dashed bg-card/80 p-8 text-center">
              <p className="text-sm text-muted-foreground">Every workflow starts with a trigger.</p>
              <Button onClick={() => setPalette(true)}>
                <Plus />
                Add first node
              </Button>
            </div>
          </div>
        )}
        {tip && (
          <div
            role="alert"
            className="pointer-events-none fixed z-50 rounded-md bg-foreground px-2 py-1 text-xs text-background"
            style={{ left: tip.x + 12, top: tip.y + 12 }}
          >
            {tip.text}
          </div>
        )}
      </div>
    </TypesContext>
  )
}
