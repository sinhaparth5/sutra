import dagre from '@dagrejs/dagre'
import type { Edge, Node } from '@xyflow/react'
import { createContext } from 'react'

import type { Definition, ExecutionStatus, NodeType } from './api'

export type DefNode = Definition['nodes'][number]
export type DefEdge = Definition['edges'][number]
/** A node's state in the overlaid run: live frames carry per-port counts, stored runs only the total. */
export type Run = {
  status: ExecutionStatus | 'SKIPPED'
  durationMs?: number
  ports?: Record<string, number>
  items?: number
  error?: string | null
}
export type FlowNode = Node<{ def: DefNode; run?: Run }, 'sutra'>
export type FlowEdge = Edge<{ count?: number }, 'sutra'>
export type DefNote = NonNullable<Definition['notes']>[number]
export type NoteColor = DefNote['color']
export const noteColors: NoteColor[] = ['yellow', 'blue', 'green', 'pink', 'purple']
/** A sticky note: on the canvas beside the nodes, never connected, laid out or run. */
export type NoteNode = Node<{ text: string; color: NoteColor }, 'note'>
export type CanvasNode = FlowNode | NoteNode
export const isFlow = (n: CanvasNode): n is FlowNode => n.type === 'sutra'
export type Types = ReadonlyMap<string, NodeType>
/** Node-type catalog for the canvas's nodes, so 200 nodes share one lookup. */
export const TypesContext = createContext<Types>(new Map())
/** False on a read-only canvas (an execution replay). */
export const EditableContext = createContext(true)
/** Ids of nodes with pinned data (a badge on the canvas). */
export const PinsContext = createContext<ReadonlySet<string>>(new Set())

/** dataTransfer type for dragging a palette item onto the canvas. */
export const DRAG_TYPE = 'application/x-sutra-node'

export const groups = ['Triggers', 'Flow', 'Data', 'Actions'] as const
export type Group = (typeof groups)[number]

const meta: Record<string, { label: string; group: Group; params?: Record<string, unknown> }> = {
  manualTrigger: { label: 'Manual trigger', group: 'Triggers' },
  scheduleTrigger: { label: 'Schedule', group: 'Triggers', params: { cron: '0 * * * *' } },
  webhookTrigger: { label: 'Webhook', group: 'Triggers', params: { method: 'POST', path: 'hook' } },
  formTrigger: {
    label: 'Form',
    group: 'Triggers',
    params: {
      path: 'contact',
      title: 'Contact us',
      fields: [
        { label: 'Name', type: 'text', required: true },
        { label: 'Email', type: 'email', required: true },
        { label: 'Message', type: 'textarea' },
      ],
    },
  },
  chatTrigger: {
    label: 'Chat message',
    group: 'Triggers',
    params: { path: 'chat', title: 'Chat', welcomeMessage: 'Hi! How can I help?' },
  },
  executeWorkflowTrigger: { label: 'When called by a workflow', group: 'Triggers' },
  errorTrigger: { label: 'Error trigger', group: 'Triggers' },
  gmailTrigger: {
    label: 'Gmail: new email',
    group: 'Triggers',
    params: { credential: '', query: 'in:inbox', pollMinutes: 1 },
  },
  imapTrigger: {
    label: 'Email (IMAP): new email',
    group: 'Triggers',
    params: { credential: '', mailbox: 'INBOX', search: 'UNSEEN', pollMinutes: 1 },
  },
  mqttTrigger: {
    label: 'MQTT: new message',
    group: 'Triggers',
    params: { credential: '', topic: 'sensors/#', qos: 0 },
  },
  rssTrigger: { label: 'RSS: new entry', group: 'Triggers', params: { url: '', pollMinutes: 5 } },
  fileTrigger: {
    label: 'Files: changed in a folder',
    group: 'Triggers',
    params: { path: 'inbox', events: ['created'], glob: '*', stableMs: 1000, pollSeconds: 5 },
  },
  githubTrigger: {
    label: 'GitHub: repository event',
    group: 'Triggers',
    params: { credential: '', owner: '', repo: '', events: ['push'] },
  },
  telegramTrigger: { label: 'Telegram: bot update', group: 'Triggers', params: { credential: '' } },
  if: { label: 'If', group: 'Flow', params: { combine: 'and', conditions: [] } },
  filter: { label: 'Filter', group: 'Flow', params: { combine: 'and', conditions: [] } },
  wait: { label: 'Wait', group: 'Flow', params: { amount: 5, unit: 'seconds' } },
  executeWorkflow: { label: 'Run workflow', group: 'Flow', params: { workflowId: '' } },
  stopAndError: { label: 'Stop and error', group: 'Flow', params: { message: '' } },
  noOp: { label: 'No operation', group: 'Flow' },
  switch: { label: 'Switch', group: 'Flow', params: { mode: 'rules', rules: [{ conditions: [] }] } },
  merge: { label: 'Merge', group: 'Flow', params: { mode: 'append' } },
  setFields: { label: 'Set fields', group: 'Data', params: { fields: [] } },
  sort: { label: 'Sort', group: 'Data', params: { fields: [{ field: '', order: 'asc' }] } },
  limit: { label: 'Limit', group: 'Data', params: { maxItems: 10, keep: 'first' } },
  removeDuplicates: { label: 'Remove duplicates', group: 'Data', params: { compare: 'allFields' } },
  aggregate: {
    label: 'Aggregate',
    group: 'Data',
    params: { groupBy: [], fields: [{ operation: 'count' }] },
  },
  splitOut: { label: 'Split out', group: 'Data', params: { field: '' } },
  dateTime: { label: 'Date & time', group: 'Data', params: { operation: 'format' } },
  crypto: { label: 'Crypto', group: 'Data', params: { action: 'hash', value: '' } },
  html: {
    label: 'HTML Extract',
    group: 'Data',
    params: { value: '{{ $json.data }}', extract: [{ key: 'title', selector: 'title' }] },
  },
  xml: { label: 'XML', group: 'Data', params: { mode: 'toJson', value: '{{ $json.data }}' } },
  code: { label: 'Code', group: 'Data', params: { code: 'return items' } },
  dataTable: { label: 'Data table', group: 'Data', params: { table: '', operation: 'insert', values: {} } },
  httpRequest: { label: 'HTTP request', group: 'Actions', params: { method: 'GET', url: '' } },
  sendEmail: {
    label: 'Send email',
    group: 'Actions',
    params: { credential: '', from: '', to: '', subject: '', text: '' },
  },
  'googleSheets.readRows': {
    label: 'Google Sheets: read rows',
    group: 'Actions',
    params: { credential: '', spreadsheetId: '', range: 'Sheet1' },
  },
  'googleSheets.updateRow': {
    label: 'Google Sheets: update row',
    group: 'Actions',
    params: { credential: '', spreadsheetId: '', sheet: 'Sheet1', keyColumn: 'id', values: {} },
  },
  'googleDrive.upload': {
    label: 'Google Drive: upload file',
    group: 'Actions',
    params: { credential: '', name: '', data: '{{ $json.data }}' },
  },
  aiAgent: {
    label: 'AI Agent',
    group: 'Actions',
    params: {
      provider: 'anthropic',
      credential: '',
      model: 'claude-opus-5-5',
      prompt: '{{ $json.message }}',
      tools: [],
    },
  },
  mqtt: {
    label: 'MQTT: publish',
    group: 'Actions',
    params: { credential: '', topic: '', payload: '{{ $json }}', qos: 0, retain: false },
  },
  readWriteFile: { label: 'Read / write file', group: 'Actions', params: { operation: 'read', path: '' } },
  executeCommand: { label: 'Execute command', group: 'Actions', params: { command: '' } },
  respondToWebhook: { label: 'Respond to webhook', group: 'Actions' },
  respondToChat: { label: 'Respond to chat', group: 'Actions', params: { message: '{{ $json.text }}' } },
}
export const labelOf = (type: string) => meta[type]?.label ?? type
export const groupOf = (type: string) => meta[type]?.group ?? 'Actions'

const caseIndex = (port: string) => (/^case_(\d+)$/.test(port) ? Number(port.slice(5)) : -1)

/**
 * Output ports in display order: the type's outputs, `case_0..N` for a switch (one per rule, or in
 * expression mode one past the highest wired case), `error` with onError=errorPort, and any port an
 * edge still uses so a stale edge stays visible instead of vanishing.
 */
export function outputsOf(node: DefNode, type: NodeType | undefined, used: string[] = []): string[] {
  const p = node.parameters ?? {}
  let outs = type?.outputs ?? []
  if (node.type === 'switch' && !p.fallback) outs = outs.filter((o) => o !== 'fallback')
  // dataTable: true/false for exists, main for every other operation.
  if (node.type === 'dataTable')
    outs = outs.filter((o) => (p.operation === 'exists') === (o === 'true' || o === 'false'))
  if (type?.casePorts) {
    const n =
      p.mode === 'expression'
        ? Math.max(0, ...used.map(caseIndex)) + 2
        : Array.isArray(p.rules)
          ? p.rules.length
          : 0
    outs = [...Array.from({ length: n }, (_, i) => `case_${i}`), ...outs]
  }
  if (node.onError === 'errorPort') outs = [...outs, 'error']
  return [...new Set([...outs, ...used])]
}

/** Input handles: fixed by the type, or for merge (-1) one more than the highest wired. */
export const inputsOf = (type: NodeType | undefined, used: number[] = []) =>
  !type ? 1 : type.inputs >= 0 ? type.inputs : Math.max(0, ...used) + 2

/** Why this connection is refused, or null. Mirrors the backend validator (core/validate.cpp). */
export function connectError(
  c: { source: string; target: string; sourceHandle?: string | null; targetHandle?: string | null },
  edges: Pick<FlowEdge, 'source' | 'target' | 'sourceHandle' | 'targetHandle'>[],
): string | null {
  if (c.source === c.target) return 'A node cannot connect to itself'
  if (
    edges.some(
      (e) =>
        e.source === c.source &&
        e.target === c.target &&
        (e.sourceHandle ?? 'main') === (c.sourceHandle ?? 'main') &&
        (e.targetHandle ?? '0') === (c.targetHandle ?? '0'),
    )
  )
    return 'Already connected'
  // A path target → … → source would close a loop.
  const seen = new Set([c.target])
  const stack = [c.target]
  while (stack.length) {
    const at = stack.pop()!
    if (at === c.source) return 'That would create a loop'
    for (const e of edges) {
      if (e.source !== at || seen.has(e.target)) continue
      seen.add(e.target)
      stack.push(e.target)
    }
  }
  return null
}

/** Items the run sent down this edge, or undefined while unknown. */
export function edgeCount(e: FlowEdge, edges: FlowEdge[], runs: Record<string, Run>) {
  const r = runs[e.source]
  const port = e.sourceHandle ?? 'main'
  if (r?.ports) return r.ports[port] ?? 0
  // ponytail: a stored run keeps only the node's total, so it labels a source with one wired port;
  // per-port counts in node_runs if replays of If/Switch need them.
  return edges.every((x) => x.source !== e.source || (x.sourceHandle ?? 'main') === port)
    ? r?.items
    : undefined
}

const edgeId = (e: DefEdge) => `${e.source}:${e.sourcePort ?? 'main'}->${e.target}:${e.targetPort ?? 0}`

export const noteNode = (n: DefNote): NoteNode => ({
  id: n.id,
  type: 'note',
  position: n.position,
  width: n.size?.width ?? 240,
  height: n.size?.height ?? 160,
  zIndex: -1, // behind nodes and edges
  data: { text: n.text ?? '', color: n.color ?? 'yellow' },
})

export function toFlow(def: Definition): { nodes: CanvasNode[]; edges: FlowEdge[] } {
  return {
    nodes: [
      ...def.nodes.map(({ position, ...n }, i): FlowNode => ({
        id: n.id,
        type: 'sutra',
        position: { x: position?.x ?? i * 280, y: position?.y ?? 0 },
        data: { def: n },
      })),
      ...(def.notes ?? []).map(noteNode),
    ],
    edges: def.edges.map((e) => ({
      id: edgeId(e),
      type: 'sutra',
      source: e.source,
      target: e.target,
      sourceHandle: e.sourcePort ?? 'main',
      targetHandle: String(e.targetPort ?? 0),
    })),
  }
}

export function toDefinition(base: Definition, nodes: CanvasNode[], edges: FlowEdge[]): Definition {
  const { notes: _, ...rest } = base
  const notes = nodes.filter((n) => !isFlow(n)).map(toNote)
  return {
    ...rest,
    nodes: nodes.filter(isFlow).map((n) => ({
      ...n.data.def,
      position: { x: Math.round(n.position.x), y: Math.round(n.position.y) },
    })),
    edges: edges.map((e) => ({
      source: e.source,
      sourcePort: e.sourceHandle ?? 'main',
      target: e.target,
      targetPort: Number(e.targetHandle ?? 0),
    })),
    ...(notes.length > 0 && { notes }),
  }
}

const toNote = (n: NoteNode): DefNote => ({
  id: n.id,
  text: n.data.text,
  position: { x: Math.round(n.position.x), y: Math.round(n.position.y) },
  size: {
    width: Math.round(n.width ?? n.measured?.width ?? 240),
    height: Math.round(n.height ?? n.measured?.height ?? 160),
  },
  color: n.data.color,
})

export const flowEdge = (e: DefEdge): FlowEdge =>
  toFlow({ version: 1, name: '', nodes: [], edges: [e] }).edges[0]!

/** A fresh node with a unique name (the backend rejects duplicates) and the required parameters. */
export function newNode(
  type: string,
  taken: Iterable<string>,
  position: { x: number; y: number },
  base = labelOf(type),
): FlowNode {
  const names = new Set(taken)
  let name = base
  for (let i = 2; names.has(name); i++) name = `${base} ${i}`
  const def: DefNode = {
    id: crypto.randomUUID(),
    name,
    type,
    typeVersion: 1,
    parameters: structuredClone(meta[type]?.params ?? {}),
    disabled: false,
    retryOnFail: false,
    maxTries: 3,
    timeoutMs: 0,
    onError: 'stop',
  }
  return { id: def.id, type: 'sutra', position, data: { def } }
}

/** The selected nodes and notes and the edges among them, as a definition for the clipboard. */
export function copyText(base: Definition, nodes: CanvasNode[], edges: FlowEdge[]): string | null {
  const ids = new Set(nodes.filter((n) => n.selected).map((n) => n.id))
  if (!ids.size) return null
  const def = toDefinition(
    base,
    nodes.filter((n) => ids.has(n.id)),
    edges.filter((e) => ids.has(e.source) && ids.has(e.target)),
  )
  const { name, notes } = def
  return JSON.stringify({ version: 1, name, nodes: def.nodes, edges: def.edges, notes }, null, 2)
}

/** Clipboard text back into fresh nodes (new ids, unique names, offset) and their edges; null if it isn't a definition. */
export function pasteFlow(text: string, taken: Iterable<string>, offset = 40) {
  let def: Partial<Definition> | null
  try {
    def = JSON.parse(text) as Partial<Definition> | null
  } catch {
    return null
  }
  if (!Array.isArray(def?.nodes) || !def.nodes.every((n) => typeof n?.type === 'string')) return null
  const names = new Set(taken)
  const ids = new Map<string, string>()
  const nodes = def.nodes.map(({ position, ...n }) => {
    const fresh = newNode(
      n.type,
      names,
      { x: (position?.x ?? 0) + offset, y: (position?.y ?? 0) + offset },
      typeof n.name === 'string' ? n.name : undefined,
    )
    const d = fresh.data.def
    names.add(d.name)
    ids.set(n.id, d.id)
    return { ...fresh, data: { def: { ...d, ...n, id: d.id, name: d.name } } }
  })
  const edges = (Array.isArray(def.edges) ? def.edges : []).flatMap((e) => {
    const source = ids.get(e?.source)
    const target = ids.get(e?.target)
    return source && target ? [flowEdge({ ...e, source, target })] : []
  })
  const notes = (Array.isArray(def.notes) ? def.notes : []).flatMap((n) =>
    n?.position
      ? [
          noteNode({
            ...n,
            id: crypto.randomUUID(),
            position: { x: n.position.x + offset, y: n.position.y + offset },
          }),
        ]
      : [],
  )
  return { nodes, edges, notes }
}

/** Left→right dagre layout snapped to `grid`; triggers, having no inputs, land in the first column. Notes stay put. */
export function layout<N extends CanvasNode>(nodes: N[], edges: FlowEdge[], grid = 20): N[] {
  const g = new dagre.graphlib.Graph()
  g.setGraph({ rankdir: 'LR', nodesep: 40, ranksep: 100 })
  g.setDefaultEdgeLabel(() => ({}))
  for (const n of nodes.filter(isFlow))
    g.setNode(n.id, { width: n.measured?.width ?? 224, height: n.measured?.height ?? 64 })
  for (const e of edges) g.setEdge(e.source, e.target)
  dagre.layout(g)
  const snap = (v: number) => Math.round(v / grid) * grid
  return nodes.map((n) => {
    if (!isFlow(n)) return n
    const p = g.node(n.id)
    return { ...n, position: { x: snap(p.x - p.width / 2), y: snap(p.y - p.height / 2) } }
  })
}
