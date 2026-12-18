// Run: pnpm dlx --allow-build=esbuild tsx src/lib/graph.check.ts
import type { Definition, NodeType } from './api'
import {
  connectError,
  copyText,
  inputsOf,
  layout,
  newNode,
  outputsOf,
  pasteFlow,
  toDefinition,
  toFlow,
  type DefNode,
} from './graph'

const ok = (cond: boolean, what: string) => {
  if (!cond) throw new Error(`graph check failed: ${what}`)
}
const eq = (a: unknown, b: unknown, what: string) =>
  ok(JSON.stringify(a) === JSON.stringify(b), `${what}: ${JSON.stringify(a)}`)

const t = (type: string, o: Partial<NodeType> = {}): NodeType => ({
  type,
  source: 'builtin',
  trigger: false,
  inputs: 1,
  outputs: ['main'],
  casePorts: false,
  parameters: {},
  ...o,
})
const n = (type: string, o: Partial<DefNode> = {}) => ({
  ...newNode(type, [], { x: 0, y: 0 }).data.def,
  ...o,
})

// Ports
const sw = t('switch', { outputs: ['fallback'], casePorts: true })
eq(outputsOf(n('if'), t('if', { outputs: ['true', 'false'] })), ['true', 'false'], 'if ports')
eq(outputsOf(n('switch', { parameters: { rules: [{}, {}] } }), sw), ['case_0', 'case_1'], 'switch rules')
eq(
  outputsOf(n('switch', { parameters: { rules: [{}], fallback: true } }), sw),
  ['case_0', 'fallback'],
  'switch fallback',
)
eq(
  outputsOf(n('switch', { parameters: { mode: 'expression' } }), sw, ['case_2']),
  ['case_0', 'case_1', 'case_2', 'case_3'],
  'switch expression',
)
const dt = t('dataTable', { outputs: ['main', 'true', 'false'] })
eq(outputsOf(n('dataTable'), dt), ['main'], 'dataTable ports')
eq(
  outputsOf(n('dataTable', { parameters: { operation: 'exists' } }), dt),
  ['true', 'false'],
  'dataTable exists',
)
eq(outputsOf(n('code', { onError: 'errorPort' }), t('code')), ['main', 'error'], 'error port')
eq(outputsOf(n('code'), t('code'), ['gone']), ['main', 'gone'], 'stale port kept')
eq(
  [inputsOf(t('merge', { inputs: -1 })), inputsOf(t('merge', { inputs: -1 }), [0, 1])],
  [2, 3],
  'merge inputs',
)
eq(inputsOf(t('manualTrigger', { inputs: 0 })), 0, 'trigger inputs')

// Connections: a → b → c
const es = [
  { source: 'a', target: 'b', sourceHandle: 'main', targetHandle: '0' },
  { source: 'b', target: 'c', sourceHandle: 'true', targetHandle: '0' },
]
eq(connectError({ source: 'c', target: 'a' }, es), 'That would create a loop', 'cycle')
eq(connectError({ source: 'b', target: 'b' }, es), 'A node cannot connect to itself', 'self loop')
eq(
  connectError({ source: 'a', target: 'b', sourceHandle: 'main', targetHandle: '0' }, es),
  'Already connected',
  'duplicate',
)
eq(
  connectError({ source: 'a', target: 'c', sourceHandle: 'main', targetHandle: '0' }, es),
  null,
  'diamond ok',
)

// Round trip keeps everything the backend stores; positions are rounded to integers.
const def: Definition = {
  version: 1,
  name: 'rt',
  maxConcurrency: 2,
  nodes: [
    { ...n('manualTrigger'), id: 'a', name: 'A', position: { x: 10, y: 20 } },
    { ...n('if'), id: 'b', name: 'B', position: { x: 300, y: 20 } },
  ],
  edges: [{ source: 'a', sourcePort: 'main', target: 'b', targetPort: 0 }],
}
const f = toFlow(def)
eq(toDefinition(def, f.nodes, f.edges), def, 'round trip')
f.nodes[0]!.position = { x: 10.6, y: 19.4 }
eq(toDefinition(def, f.nodes, f.edges).nodes[0]!.position, { x: 11, y: 19 }, 'rounded position')

// New nodes get unique names and the required parameters.
eq(newNode('if', ['If', 'If 2'], { x: 0, y: 0 }).data.def.name, 'If 3', 'unique name')
ok('conditions' in (newNode('if', [], { x: 0, y: 0 }).data.def.parameters ?? {}), 'if has conditions')

// Copy takes the selection and only its inner edges; paste re-ids, renames and offsets.
const g = toFlow(def)
eq(copyText(def, g.nodes, g.edges), null, 'nothing selected')
g.nodes[1]!.selected = true
const one = JSON.parse(copyText(def, g.nodes, g.edges)!) as Definition
eq([one.nodes.length, one.edges.length], [1, 0], 'copy drops edges leaving the selection')
g.nodes[0]!.selected = true
const p = pasteFlow(copyText(def, g.nodes, g.edges)!, ['A', 'B'])!
eq(
  p.nodes.map((x) => x.data.def.name),
  ['A 2', 'B 2'],
  'pasted names unique',
)
ok(
  p.nodes.every((x) => x.id !== 'a' && x.id !== 'b' && x.id === x.data.def.id),
  'pasted ids fresh',
)
eq(p.nodes[1]!.position, { x: 340, y: 60 }, 'pasted offset')
eq([p.edges[0]!.source, p.edges[0]!.target], [p.nodes[0]!.id, p.nodes[1]!.id], 'pasted edge remapped')
eq(p.nodes[1]!.data.def.parameters, def.nodes[1]!.parameters, 'pasted params kept')
eq(pasteFlow('hello', []), null, 'not json')
eq(pasteFlow('{"nodes":[{}]}', []), null, 'not a definition')

// Layout runs left→right on the grid: trigger first, its successor further right.
const l = layout(
  toFlow({ ...def, nodes: def.nodes.map((x) => ({ ...x, position: { x: 0, y: 0 } })) }).nodes,
  g.edges,
)
ok(l[0]!.position.x < l[1]!.position.x, 'trigger left of if')
ok(
  l.every((x) => x.position.x % 20 === 0 && x.position.y % 20 === 0),
  'layout on grid',
)

// Notes round-trip beside nodes, copy and paste with fresh ids, and stay put in a layout.
const withNote: Definition = {
  ...def,
  notes: [
    {
      id: 'n',
      text: '**hi**',
      position: { x: 0, y: -200 },
      size: { width: 300, height: 100 },
      color: 'blue',
    },
  ],
}
const h = toFlow(withNote)
eq(toDefinition(withNote, h.nodes, h.edges), withNote, 'notes round trip')
ok(!('notes' in toDefinition(def, toFlow(def).nodes, [])), 'no notes key when empty')
h.nodes[2]!.selected = true
const pn = pasteFlow(copyText(withNote, h.nodes, h.edges)!, [])!
eq([pn.nodes.length, pn.notes.length], [0, 1], 'copy takes a lone note')
ok(pn.notes[0]!.id !== 'n' && pn.notes[0]!.position.x === 40, 'pasted note re-ided and offset')
eq(layout(h.nodes, h.edges)[2]!.position, { x: 0, y: -200 }, 'layout leaves notes')

console.log('graph ok')
