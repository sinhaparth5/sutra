import '@xyflow/react/style.css'

import { Link, useBlocker } from '@tanstack/react-router'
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
import {
  ClipboardPaste,
  Copy,
  CopyPlus,
  Eye,
  EyeOff,
  Keyboard,
  LayoutGrid,
  History as HistoryIcon,
  LocateFixed,
  Maximize,
  Play,
  Plus,
  Radio,
  RotateCcw,
  Save,
  Settings2,
  Square,
  SquareMousePointer,
  SquarePen,
  StickyNote,
  Sparkles,
  Trash2,
  X,
  LayoutTemplate,
  ChartGantt,
  MessageCircle,
} from 'lucide-react'
import { useEffect, useMemo, useRef, useState } from 'react'

import { Inspector, RunPanel, WorkflowPicker } from '@/components/editor/inspector'
import { StatusBadge, type ExecutionStatus as BadgeStatus } from '@/components/status-badge'
import { useRegisterCommands, type PageCommand } from '@/lib/commands'
import { ancestors } from '@/lib/params'
import { Assistant } from '@/components/editor/assistant'
import { History } from '@/components/editor/history'
import { NodePalette } from '@/components/editor/node-palette'
import { Shortcuts } from '@/components/editor/shortcuts'
import { TemplateGallery } from '@/components/template-gallery'
import { Timeline } from '@/components/editor/timeline'
import { ChatPanel } from '@/components/editor/chat-panel'
import { NoteNode } from '@/components/editor/note-node'
import { WorkflowEdge, WorkflowNode } from '@/components/editor/workflow-node'
import { Badge } from '@/components/ui/badge'
import { Button } from '@/components/ui/button'
import {
  ContextMenu,
  ContextMenuContent,
  ContextMenuItem,
  ContextMenuSeparator,
  ContextMenuShortcut,
  ContextMenuTrigger,
} from '@/components/ui/context-menu'
import {
  Dialog,
  DialogContent,
  DialogDescription,
  DialogFooter,
  DialogHeader,
  DialogTitle,
} from '@/components/ui/dialog'
import {
  Popover,
  PopoverContent,
  PopoverDescription,
  PopoverHeader,
  PopoverTitle,
  PopoverTrigger,
} from '@/components/ui/popover'
import { Switch } from '@/components/ui/switch'
import { api, type ExecutionDetail, type NodeType, type Workflow } from '@/lib/api'
import { setCrumb } from '@/lib/crumb'
import {
  connectError,
  copyText,
  DRAG_TYPE,
  edgeCount,
  EditableContext,
  flowEdge,
  isFlow,
  newNode,
  noteNode,
  layout,
  outputsOf,
  pasteFlow,
  toDefinition,
  toFlow,
  PinsContext,
  TypesContext,
  type CanvasNode,
  type FlowEdge,
  type FlowNode,
} from '@/lib/graph'
import {
  useCancelExecution,
  usePins,
  useRetryExecution,
  useRunWorkflow,
  useSaveWorkflow,
} from '@/lib/queries'
import { foldOverlay, onFrame, replayOverlay, type Overlay } from '@/lib/telemetry'
import { toast } from 'sonner'

const nodeTypes = { sutra: WorkflowNode, note: NoteNode }
const edgeTypes = { sutra: WorkflowEdge }
const GRID = 20

/** Typing in a field (inputs, Monaco's textarea, contenteditable) keeps its own keys. */
const typing = (t: EventTarget | null) =>
  t instanceof HTMLElement && (t.isContentEditable || /^(INPUT|TEXTAREA|SELECT)$/.test(t.tagName))

/** The definition as the canvas would save it, for the dirty check. */
const snapshot = (w: Workflow) => {
  const f = toFlow(w.definition)
  return { ...f, json: JSON.stringify(toDefinition(w.definition, f.nodes, f.edges)) }
}

type Props = {
  workflow: Workflow
  types: NodeType[]
  /** Read-only replay of this execution (it keeps updating while it runs). */
  replay?: ExecutionDetail
}

export function Editor(props: Props) {
  return (
    <ReactFlowProvider>
      <Canvas {...props} />
    </ReactFlowProvider>
  )
}

function Canvas({ workflow, types, replay }: Props) {
  const ro = !!replay
  const typeMap = useMemo(() => new Map(types.map((t) => [t.type, t])), [types])
  const pins = usePins(workflow.id).data
  const pinned = useMemo(() => new Set(Object.keys(pins ?? {})), [pins])
  const [initial] = useState(() => snapshot(workflow))
  const [nodes, setNodes, onNodesChange] = useNodesState<CanvasNode>(initial.nodes)
  const flow = nodes.filter(isFlow)
  const [edges, setEdges, onEdgesChange] = useEdgesState<FlowEdge>(initial.edges)
  const [saved, setSaved] = useState({ version: workflow.version, json: initial.json })
  const [name, setName] = useState(workflow.definition.name)
  const [errorWorkflow, setErrorWorkflow] = useState(workflow.definition.errorWorkflow)
  const [alerts, setAlerts] = useState(workflow.definition.alerts !== false)
  const [palette, setPalette] = useState(false)
  // Where the next node picked in the palette goes: the spot right-clicked for "Add node here".
  const [paletteAt, setPaletteAt] = useState<XYPosition>()
  // What was right-clicked; `claimed` tells the menu trigger that the canvas handled this click.
  const [menu, setMenu] = useState<Menu>()
  const claimed = useRef(false)
  const [help, setHelp] = useState(false)
  const [historyOpen, setHistoryOpen] = useState(false)
  const [assistantOpen, setAssistantOpen] = useState(false)
  const [gallery, setGallery] = useState(false)
  const [inspecting, setInspecting] = useState<string>()
  const [timelineOpen, setTimelineOpen] = useState(false)
  const [chatOpen, setChatOpen] = useState(false)
  const [tip, setTip] = useState<{ x: number; y: number; text: string }>()
  const wrapper = useRef<HTMLDivElement>(null)
  const { screenToFlowPosition, fitView, deleteElements, setCenter } = useReactFlow()
  const save = useSaveWorkflow(workflow.id)
  const run = useRunWorkflow(workflow.id)
  const cancel = useCancelExecution()
  const retry = useRetryExecution()
  const [listening, setListening] = useState<Listening>()

  // Live overlay: the editor follows every new run of this workflow, a replay only its execution.
  const [overlay, setOverlay] = useState<Overlay>(() => (replay ? replayOverlay(replay) : { runs: {} }))
  const latest = useRef(overlay)
  useEffect(
    () =>
      onFrame((f) => {
        const next = foldOverlay(latest.current, f, ro ? undefined : workflow.id)
        if (next === latest.current) return
        latest.current = next
        setOverlay(next)
        // A test run's failure opens the failed node's inspector, whose output pane shows the error.
        if (!ro && f.type === 'NODE_FAILED' && (next.mode === 'manual' || next.mode === 'test'))
          setInspecting(f.nodeId)
      }),
    [ro, workflow.id],
  )
  const shownNodes = useMemo(
    () =>
      nodes.map((n) => {
        const r = isFlow(n) && overlay.runs[n.id]
        return r ? { ...n, data: { ...n.data, run: r } } : n
      }),
    [nodes, overlay],
  )
  const shownEdges = useMemo(
    () =>
      edges.map((e) => {
        const count = edgeCount(e, edges, overlay.runs)
        return count === undefined ? e : { ...e, data: { ...e.data, count } }
      }),
    [edges, overlay],
  )

  const current = useMemo(() => {
    const { errorWorkflow: _, alerts: _a, ...def } = toDefinition(workflow.definition, nodes, edges)
    return { ...def, name, ...(errorWorkflow && { errorWorkflow }), ...(!alerts && { alerts }) }
  }, [workflow.definition, nodes, edges, name, errorWorkflow, alerts])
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
      setName(workflow.definition.name)
      setAlerts(workflow.definition.alerts !== false)
      setErrorWorkflow(workflow.definition.errorWorkflow)
    }
  }

  // Undo history of whole definitions, recorded when a change settles (not on every drag frame).
  // ponytail: snapshots of the full JSON, capped at 100; diff-based history if workflows get huge.
  const history = useRef({ stack: [json], at: 0 })
  const dragging = nodes.some((n) => n.dragging || n.resizing)
  useEffect(() => {
    const h = history.current
    if (dragging || json === h.stack[h.at]) return
    h.stack = [...h.stack.slice(0, h.at + 1), json].slice(-100)
    h.at = h.stack.length - 1
  }, [json, dragging])
  const travel = (step: number) => {
    const h = history.current
    const at = h.at + step
    if (at < 0 || at >= h.stack.length) return
    h.at = at
    const def = JSON.parse(h.stack[at]!) as Workflow['definition']
    const f = toFlow(def)
    setName(def.name)
    setAlerts(def.alerts !== false)
    setNodes(f.nodes)
    setEdges(f.edges)
  }

  /** An assistant proposal onto the canvas: one undo step, unsaved. Notes it left out stay. */
  const applyProposal = (def: Workflow['definition']) => {
    const f = toFlow({ ...def, notes: def.notes ?? current.notes })
    setName(def.name)
    setNodes(f.nodes)
    setEdges(f.edges)
    requestAnimationFrame(() => void fitView({ maxZoom: 1, duration: 200 }))
  }

  const saveNow = () => dirty && save.mutate({ version: workflow.version, definition: current })
  // The engine runs the stored definition, so unsaved edits are saved first.
  const testRun = () =>
    dirty
      ? save.mutateAsync({ version: workflow.version, definition: current }).then(
          () => run.mutate(),
          () => {},
        )
      : run.mutate()
  const listen = () =>
    (dirty ? save.mutateAsync({ version: workflow.version, definition: current }) : Promise.resolve())
      .then(() => api.listenWebhookTest(workflow.id))
      .then(setListening, (e: Error) =>
        toast.error('Could not listen for test events', { description: e.message }),
      )
  // The chat panel's test URL: the first chatTrigger's /chat-test path from a fresh listener.
  const listenChat = () =>
    (dirty ? save.mutateAsync({ version: workflow.version, definition: current }) : Promise.resolve())
      .then(() => api.listenWebhookTest(workflow.id))
      .then((l) => {
        const hook = l.webhooks.find((w) => w.path.startsWith('/chat-test/'))
        if (!hook) throw new Error('The workflow has no enabled chat trigger.')
        return { path: hook.path, expiresAt: l.expiresAt }
      })
  const autoLayout = () => {
    setNodes((ns) => layout(ns, edges, GRID))
    requestAnimationFrame(() => void fitView({ maxZoom: 1, duration: 200 }))
  }
  const toggleDisabled = () =>
    setNodes((ns) =>
      ns.map((n) =>
        n.selected && isFlow(n)
          ? { ...n, data: { ...n.data, def: { ...n.data.def, disabled: !n.data.def.disabled } } }
          : n,
      ),
    )
  const selected = nodes.filter((n) => n.selected)
  const selectedFlow = flow.filter((n) => n.selected)
  const copySelection = () => {
    const text = copyText(workflow.definition, nodes, edges)
    if (text) void navigator.clipboard.writeText(text).then(() => toast.success('Copied'))
  }
  const duplicate = () => {
    const text = copyText(workflow.definition, nodes, edges)
    if (text) paste(text)
  }
  const pasteClipboard = () =>
    void navigator.clipboard.readText().then(
      (t) => paste(t) || toast.error('The clipboard holds no sutra nodes'),
      () => toast.error('Clipboard access was denied', { description: `Use ${modKey}+V instead.` }),
    )
  const removeSelection = () => void deleteElements({ nodes: selected.map((n) => ({ id: n.id })) })
  /** Right-clicking a node outside the selection makes it the selection, as file managers do. */
  const claim = (m: Menu) => {
    claimed.current = true
    setMenu(m)
    if (m.kind === 'node' && !nodes.find((n) => n.id === m.id)?.selected)
      setNodes((ns) => ns.map((n) => ({ ...n, selected: n.id === m.id })))
  }
  const paste = (text: string) => {
    const p = pasteFlow(
      text,
      flow.map((n) => n.data.def.name),
    )
    if (!p || !(p.nodes.length + p.notes.length)) return false
    setNodes((ns) => [
      ...ns.map((n) => (n.selected ? { ...n, selected: false } : n)),
      ...[...p.nodes, ...p.notes].map((n) => ({ ...n, selected: true })),
    ])
    setEdges((es) => [...es, ...p.edges])
    return true
  }

  /** A blank note at `at` or mid-viewport, selected. */
  const addNote = (at?: XYPosition) => {
    const r = wrapper.current!.getBoundingClientRect()
    const pos = at ?? screenToFlowPosition({ x: r.x + r.width / 2 - 120, y: r.y + r.height / 2 - 80 })
    const n = noteNode({
      id: crypto.randomUUID(),
      text: '',
      position: { x: Math.round(pos.x / GRID) * GRID, y: Math.round(pos.y / GRID) * GRID },
      color: 'yellow',
    })
    setNodes((ns) => [
      ...ns.map((x) => (x.selected ? { ...x, selected: false } : x)),
      { ...n, selected: true },
    ])
  }

  // Re-bound every render so handlers see current state; cheap next to a render.
  useEffect(() => {
    if (ro) return
    const onKey = (e: KeyboardEvent) => {
      if (e.defaultPrevented || typing(e.target)) return
      const mod = e.metaKey || e.ctrlKey
      const key = e.key.toLowerCase()
      const act = (f: () => unknown) => {
        e.preventDefault()
        f()
      }
      if (mod && key === 's') act(saveNow)
      else if (mod && key === 'enter') act(testRun)
      else if (mod && key === 'z') act(() => travel(e.shiftKey ? 1 : -1))
      else if (mod && key === 'y') act(() => travel(1))
      else if (mod || e.altKey) return
      // Single keys only on the canvas, so Tab still moves focus through the rest of the app.
      else if (e.target !== document.body && !wrapper.current?.contains(e.target as Node)) return
      else if (key === 'tab' && !e.shiftKey) act(() => setPalette(true))
      else if (key === 'l' && e.shiftKey) act(autoLayout)
      else if (key === 'n' && e.shiftKey) act(() => addNote())
      else if (key === 'd' && !e.shiftKey) act(toggleDisabled)
      else if (e.key === '?') act(() => setHelp(true))
    }
    const onCopy = (e: ClipboardEvent) => {
      if (typing(e.target) || document.getSelection()?.toString()) return
      const text = copyText(workflow.definition, nodes, edges)
      if (!text) return
      e.clipboardData?.setData('text/plain', text)
      e.preventDefault()
    }
    const onPaste = (e: ClipboardEvent) => {
      if (typing(e.target)) return
      if (paste(e.clipboardData?.getData('text/plain') ?? '')) e.preventDefault()
    }
    window.addEventListener('keydown', onKey)
    window.addEventListener('copy', onCopy)
    window.addEventListener('paste', onPaste)
    return () => {
      window.removeEventListener('keydown', onKey)
      window.removeEventListener('copy', onCopy)
      window.removeEventListener('paste', onPaste)
    }
  })

  const fit = () => void fitView({ maxZoom: 1, duration: 200 })
  const goTo = (n: FlowNode) => {
    setNodes((ns) => ns.map((x) => (x.selected === (x.id === n.id) ? x : { ...x, selected: x.id === n.id })))
    const w = n.measured?.width ?? 224
    const h = n.measured?.height ?? 64
    void setCenter(n.position.x + w / 2, n.position.y + h / 2, { zoom: 1, duration: 200 })
  }
  useRegisterCommands(
    ro
      ? []
      : [
          ...(
            [
              ['add', 'Add node…', Plus, () => setPalette(true)],
              ['run', 'Run', Play, testRun],
              ['save', 'Save', Save, saveNow],
              ['layout', 'Auto-layout', LayoutGrid, autoLayout],
              ['fit', 'Fit view', Maximize, fit],
              ['history', 'Version history', HistoryIcon, () => setHistoryOpen(true)],
              ['assistant', 'Ask the assistant…', Sparkles, () => setAssistantOpen(true)],
            ] as const
          ).map(([id, label, icon, run]): PageCommand => ({ id, label, icon, run, group: 'Editor' })),
          ...flow.map((n): PageCommand => ({
            id: `node-${n.id}`,
            label: `Go to node ${n.data.def.name}`,
            icon: LocateFixed,
            group: 'Nodes',
            run: () => goTo(n),
          })),
        ],
  )

  useEffect(() => setCrumb({ title: name, dirty, onRename: ro ? undefined : setName }), [name, dirty, ro])
  const hasWebhook = flow.some(
    (n) => ['webhookTrigger', 'formTrigger', 'chatTrigger'].includes(n.data.def.type) && !n.data.def.disabled,
  )
  const hasChat = flow.some((n) => n.data.def.type === 'chatTrigger' && !n.data.def.disabled)
  useEffect(() => () => setCrumb(null), [])
  // ponytail: reload/close-tab still shows the browser's own prompt; pages can't restyle beforeunload.
  const leave = useBlocker({
    shouldBlockFn: () => true,
    enableBeforeUnload: dirty,
    disabled: !dirty,
    withResolver: true,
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
    const sel = selectedFlow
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
      flow.map((x) => x.data.def.name),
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

  const inspected = flow.find((n) => n.id === inspecting)
  const setDef = (id: string, def: FlowNode['data']['def']) =>
    setNodes((ns) => ns.map((n) => (n.id === id && isFlow(n) ? { ...n, data: { ...n.data, def } } : n)))

  return (
    <TypesContext value={typeMap}>
      <PinsContext value={pinned}>
        <EditableContext value={!ro}>
          <div
            ref={wrapper}
            className="relative h-[calc(100svh-3.5rem)]"
            onDragOver={(e) => {
              if (ro || !e.dataTransfer.types.includes(DRAG_TYPE)) return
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
            <ContextMenu onOpenChange={(o) => !o && setMenu(undefined)}>
              <ContextMenuTrigger
                asChild
                // Panels, buttons and the minimap keep the browser's own menu.
                onContextMenu={(e) => {
                  if (!claimed.current) e.preventDefault()
                  claimed.current = false
                }}
              >
                <ReactFlow
                  nodes={shownNodes}
                  edges={shownEdges}
                  nodeTypes={nodeTypes}
                  edgeTypes={edgeTypes}
                  onNodesChange={onNodesChange}
                  onEdgesChange={onEdgesChange}
                  onConnect={onConnect}
                  onConnectEnd={onConnectEnd}
                  isValidConnection={(c) => !connectError(c, edges)}
                  onNodeDoubleClick={(_, n) => isFlow(n) && setInspecting(n.id)}
                  onNodeContextMenu={(_, n) => claim({ kind: 'node', id: n.id })}
                  onEdgeContextMenu={(_, e) => claim({ kind: 'edge', id: e.id })}
                  onPaneContextMenu={(e) =>
                    claim({
                      kind: 'pane',
                      at: screenToFlowPosition({ x: e.clientX - 112, y: e.clientY - 30 }),
                    })
                  }
                  nodesDraggable={!ro}
                  nodesConnectable={!ro}
                  zoomOnDoubleClick={false}
                  // The inspector's buttons sit outside the canvas, but xyflow listens on the document.
                  deleteKeyCode={inspected || ro ? null : ['Backspace', 'Delete']}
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
                  {ro ? (
                    <Panel position="top-left" className="flex items-center gap-2">
                      <StatusBadge status={replay.status.toLowerCase() as BadgeStatus} />
                      {replay.workflowVersion && (
                        <Badge variant="outline" title="The saved version this run used">
                          v{replay.workflowVersion}
                        </Badge>
                      )}
                      <Button variant="outline" onClick={() => setTimelineOpen(true)}>
                        <ChartGantt />
                        Timeline
                      </Button>
                      <Button variant="outline" asChild>
                        <Link to="/workflows/$workflowId" params={{ workflowId: workflow.id }}>
                          Open in editor
                        </Link>
                      </Button>
                      {replay.status === 'QUEUED' || replay.status === 'RUNNING' ? (
                        <Button
                          variant="outline"
                          disabled={cancel.isPending}
                          onClick={() => cancel.mutate(replay.id)}
                        >
                          <Square />
                          Cancel
                        </Button>
                      ) : (
                        <Button
                          variant="outline"
                          disabled={retry.isPending}
                          onClick={() => retry.mutate(replay.id)}
                        >
                          <RotateCcw />
                          Retry
                        </Button>
                      )}
                    </Panel>
                  ) : (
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
                      <Button variant="outline" onClick={() => setAssistantOpen(true)}>
                        <Sparkles />
                        Assistant
                      </Button>
                      <Button
                        variant="ghost"
                        size="icon"
                        aria-label="Version history"
                        onClick={() => setHistoryOpen(true)}
                      >
                        <HistoryIcon />
                      </Button>
                      <Popover>
                        <PopoverTrigger asChild>
                          <Button variant="ghost" size="icon" aria-label="Workflow settings">
                            <Settings2 />
                          </Button>
                        </PopoverTrigger>
                        <PopoverContent align="start" className="w-80">
                          <PopoverHeader>
                            <PopoverTitle>Error workflow</PopoverTitle>
                            <PopoverDescription>
                              Runs from its Error trigger when a scheduled or webhook run of this workflow
                              fails.
                            </PopoverDescription>
                          </PopoverHeader>
                          <WorkflowPicker
                            label="Error workflow"
                            value={errorWorkflow ?? ''}
                            onChange={setErrorWorkflow}
                          />
                          <label className="mt-2 flex items-center gap-3 text-sm">
                            <Switch
                              aria-label="Failure alerts"
                              checked={alerts}
                              onCheckedChange={setAlerts}
                            />
                            Send failure alerts (Settings → Alerts)
                          </label>
                        </PopoverContent>
                      </Popover>
                      <Button
                        variant="ghost"
                        size="icon"
                        aria-label="Keyboard shortcuts"
                        onClick={() => setHelp(true)}
                      >
                        <Keyboard />
                      </Button>
                      <Button variant="outline" disabled={run.isPending} onClick={testRun}>
                        <Play />
                        Test workflow
                      </Button>
                      {hasChat && (
                        <Button variant="outline" onClick={() => setChatOpen(true)}>
                          <MessageCircle />
                          Chat
                        </Button>
                      )}
                      {hasWebhook && (
                        <Button variant="outline" onClick={() => void listen()}>
                          <Radio />
                          Listen for test event
                        </Button>
                      )}
                    </Panel>
                  )}
                  {listening && (
                    <Panel position="top-center">
                      <TestListener listening={listening} onClose={() => setListening(undefined)} />
                    </Panel>
                  )}
                  {palette && (
                    <Panel position="top-right">
                      <NodePalette
                        types={types}
                        onPick={(t) => {
                          add(t, paletteAt)
                          setPaletteAt(undefined)
                        }}
                        onClose={() => {
                          setPalette(false)
                          setPaletteAt(undefined)
                        }}
                      />
                    </Panel>
                  )}
                </ReactFlow>
              </ContextMenuTrigger>
              <ContextMenuContent onCloseAutoFocus={(e) => e.preventDefault()}>
                {menu?.kind === 'node' && (
                  <>
                    {flow.some((n) => n.id === menu.id) && (
                      <ContextMenuItem onSelect={() => setInspecting(menu.id)}>
                        <SquarePen />
                        Open
                      </ContextMenuItem>
                    )}
                    {!ro && (
                      <>
                        <ContextMenuItem onSelect={duplicate}>
                          <CopyPlus />
                          Duplicate
                        </ContextMenuItem>
                        <ContextMenuItem onSelect={copySelection}>
                          <Copy />
                          Copy
                          <ContextMenuShortcut>{modKey}+C</ContextMenuShortcut>
                        </ContextMenuItem>
                        {selectedFlow.length > 0 && (
                          <ContextMenuItem onSelect={toggleDisabled}>
                            {selectedFlow.every((n) => n.data.def.disabled) ? <Eye /> : <EyeOff />}
                            {selectedFlow.every((n) => n.data.def.disabled) ? 'Enable' : 'Disable'}
                            <ContextMenuShortcut>D</ContextMenuShortcut>
                          </ContextMenuItem>
                        )}
                        <ContextMenuSeparator />
                        <ContextMenuItem variant="destructive" onSelect={removeSelection}>
                          <Trash2 />
                          {selected.length > 1 ? `Delete ${selected.length} nodes` : 'Delete'}
                          <ContextMenuShortcut>Del</ContextMenuShortcut>
                        </ContextMenuItem>
                      </>
                    )}
                  </>
                )}
                {menu?.kind === 'edge' && !ro && (
                  <ContextMenuItem
                    variant="destructive"
                    onSelect={() => void deleteElements({ edges: [{ id: menu.id }] })}
                  >
                    <Trash2 />
                    Delete connection
                  </ContextMenuItem>
                )}
                {menu?.kind === 'pane' && (
                  <>
                    {!ro && (
                      <>
                        <ContextMenuItem
                          onSelect={() => {
                            setPaletteAt(menu.at)
                            setPalette(true)
                          }}
                        >
                          <Plus />
                          Add node here
                          <ContextMenuShortcut>Tab</ContextMenuShortcut>
                        </ContextMenuItem>
                        <ContextMenuItem onSelect={() => addNote(menu.at)}>
                          <StickyNote />
                          Add note
                          <ContextMenuShortcut>Shift+N</ContextMenuShortcut>
                        </ContextMenuItem>
                        <ContextMenuItem onSelect={pasteClipboard}>
                          <ClipboardPaste />
                          Paste
                          <ContextMenuShortcut>{modKey}+V</ContextMenuShortcut>
                        </ContextMenuItem>
                        <ContextMenuSeparator />
                      </>
                    )}
                    <ContextMenuItem
                      disabled={!nodes.length}
                      onSelect={() => setNodes((ns) => ns.map((n) => ({ ...n, selected: true })))}
                    >
                      <SquareMousePointer />
                      Select all
                    </ContextMenuItem>
                    {!ro && (
                      <ContextMenuItem disabled={!nodes.length} onSelect={autoLayout}>
                        <LayoutGrid />
                        Auto-layout
                        <ContextMenuShortcut>Shift+L</ContextMenuShortcut>
                      </ContextMenuItem>
                    )}
                    <ContextMenuItem disabled={!nodes.length} onSelect={fit}>
                      <Maximize />
                      Fit to view
                    </ContextMenuItem>
                    <ContextMenuSeparator />
                    <ContextMenuItem onSelect={() => setHelp(true)}>
                      <Keyboard />
                      Keyboard shortcuts
                      <ContextMenuShortcut>?</ContextMenuShortcut>
                    </ContextMenuItem>
                  </>
                )}
              </ContextMenuContent>
            </ContextMenu>
            {nodes.length === 0 && !palette && !ro && (
              <div className="pointer-events-none absolute inset-0 grid place-items-center">
                <div className="pointer-events-auto flex flex-col items-center gap-3 rounded-xl border border-dashed bg-card/80 p-8 text-center">
                  <p className="text-sm text-muted-foreground">Every workflow starts with a trigger.</p>
                  <div className="flex gap-2">
                    <Button onClick={() => setPalette(true)}>
                      <Plus />
                      Add first node
                    </Button>
                    <Button variant="outline" onClick={() => setAssistantOpen(true)}>
                      <Sparkles />
                      Describe what to build
                    </Button>
                    <Button variant="outline" onClick={() => setGallery(true)}>
                      <LayoutTemplate />
                      Use a template
                    </Button>
                  </div>
                </div>
              </div>
            )}
            <Shortcuts open={help} onOpenChange={setHelp} />
            {!ro && (
              <TemplateGallery
                open={gallery}
                onOpenChange={setGallery}
                onPick={(t) => {
                  setGallery(false)
                  applyProposal(t.workflow)
                }}
              />
            )}
            {!ro && (
              <History workflow={workflow} dirty={dirty} open={historyOpen} onOpenChange={setHistoryOpen} />
            )}
            {!ro && hasChat && <ChatPanel open={chatOpen} onOpenChange={setChatOpen} listen={listenChat} />}
            {!ro && (
              <Assistant
                workflowId={workflow.id}
                definition={current}
                open={assistantOpen}
                onOpenChange={setAssistantOpen}
                onApply={applyProposal}
              />
            )}
            <Dialog open={leave.status === 'blocked'} onOpenChange={(o) => !o && leave.reset?.()}>
              <DialogContent showCloseButton={false}>
                <DialogHeader>
                  <DialogTitle>Unsaved changes</DialogTitle>
                  <DialogDescription>Save your changes to “{name}” before leaving?</DialogDescription>
                </DialogHeader>
                <DialogFooter>
                  <Button variant="ghost" onClick={() => leave.reset?.()}>
                    Stay
                  </Button>
                  <Button variant="destructive" onClick={() => leave.proceed?.()}>
                    Discard
                  </Button>
                  <Button
                    disabled={save.isPending}
                    onClick={() =>
                      save
                        .mutateAsync({ version: workflow.version, definition: current })
                        .then(() => leave.proceed?.())
                    }
                  >
                    Save and leave
                  </Button>
                </DialogFooter>
              </DialogContent>
            </Dialog>
            {timelineOpen && replay && (
              <Timeline
                execution={replay}
                nameOf={(id) => flow.find((n) => n.id === id)?.data.def.name ?? id}
                onOpenChange={setTimelineOpen}
                onPick={(id) => {
                  setTimelineOpen(false)
                  setInspecting(id)
                }}
              />
            )}
            {inspected && replay && (
              <RunPanel
                workflowId={workflow.id}
                executionId={replay.id}
                node={inspected.data.def}
                onClose={() => setInspecting(undefined)}
              />
            )}
            {inspected && !replay && (
              <Inspector
                key={inspected.id}
                workflowId={workflow.id}
                node={inspected.data.def}
                type={typeMap.get(inspected.data.def.type)}
                upstream={ancestors(inspected.id, edges).map((id) => ({
                  id,
                  name: flow.find((n) => n.id === id)?.data.def.name ?? id,
                  direct: edges.some((e) => e.source === id && e.target === inspected.id),
                }))}
                onChange={(def) => setDef(inspected.id, def)}
                onClose={() => setInspecting(undefined)}
              />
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
        </EditableContext>
      </PinsContext>
    </TypesContext>
  )
}

type Menu = { kind: 'node' | 'edge'; id: string } | { kind: 'pane'; at: XYPosition }

const modKey = /Mac|iPhone|iPad/.test(navigator.userAgent) ? '⌘' : 'Ctrl'

type Listening = Awaited<ReturnType<typeof api.listenWebhookTest>>

/** The test webhook URLs with copy buttons and the seconds left in the 120 s window. */
function TestListener({ listening, onClose }: { listening: Listening; onClose: () => void }) {
  const [now, setNow] = useState(Date.now)
  useEffect(() => {
    const t = setInterval(() => setNow(Date.now()), 1000)
    return () => clearInterval(t)
  }, [])
  const left = Math.max(0, Math.round((Date.parse(listening.expiresAt) - now) / 1000))
  return (
    <div role="status" className="flex flex-col gap-1.5 rounded-lg border bg-card p-3 text-sm shadow-md">
      <div className="flex items-center gap-2">
        <Radio className={left ? 'size-4 animate-pulse text-primary' : 'size-4 text-muted-foreground'} />
        <span className="font-medium">
          {left ? `Listening for a test event · ${left}s` : 'Stopped listening'}
        </span>
        <Button variant="ghost" size="icon" className="ml-auto size-6" aria-label="Close" onClick={onClose}>
          <X />
        </Button>
      </div>
      {listening.webhooks.map((w) => {
        const url = location.origin + w.path
        return (
          <div key={w.triggerId} className="flex items-center gap-2 font-mono text-xs">
            <span className="text-muted-foreground">{w.methods.join(', ')}</span>
            {/^\/(form|chat)-test\//.test(w.path) ? (
              <a href={url} target="_blank" rel="noreferrer" className="underline">
                {url}
              </a>
            ) : (
              <span>{url}</span>
            )}
            <Button
              variant="ghost"
              size="icon"
              className="size-6"
              aria-label={`Copy ${url}`}
              onClick={() => void navigator.clipboard.writeText(url).then(() => toast.success('Copied'))}
            >
              <Copy />
            </Button>
          </div>
        )
      })}
    </div>
  )
}
