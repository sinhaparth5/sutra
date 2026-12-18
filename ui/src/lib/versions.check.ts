// Run: pnpm dlx --allow-build=esbuild tsx src/lib/versions.check.ts
import type { Definition } from './api'
import { diffDefinitions } from './versions'

const ok = (cond: boolean, what: string) => {
  if (!cond) throw new Error(`versions check failed: ${what}`)
}
const node = (id: string, name: string, parameters: Record<string, unknown> = {}, x = 0) =>
  ({ id, name, type: 'code', parameters, position: { x, y: 0 } }) as Definition['nodes'][number]
const def = (nodes: Definition['nodes'], edges: Definition['edges'] = []): Definition => ({
  version: 1,
  name: 'w',
  nodes,
  edges,
})

const a = def(
  [node('t', 'Start'), node('c', 'Code', { code: 'a' }), node('x', 'Gone')],
  [
    { source: 't', sourcePort: 'main', target: 'c', targetPort: 0 },
    { source: 'c', sourcePort: 'main', target: 'x', targetPort: 0 },
  ],
)
const b = def(
  [node('t', 'Start', {}, 400), node('c', 'Code 2', { code: 'b', mode: 'each' }), node('n', 'New')],
  [
    { source: 't', target: 'c', sourcePort: 'main', targetPort: 0 },
    { source: 'c', sourcePort: 'main', target: 'n', targetPort: 0 },
  ],
)
const d = diffDefinitions(a, b)
ok(d.added.map((n) => n.id).join() === 'n', 'added')
ok(d.removed.map((n) => n.id).join() === 'x', 'removed')
ok(d.changed.length === 1 && d.changed[0]!.node.id === 'c', 'moving Start is not a change')
ok(
  d.changed[0]!.changes.map((c) => c.key).join() === 'name,parameters.code,parameters.mode',
  'changed fields and parameters',
)
ok(d.edges.added === 1 && d.edges.removed === 1, 'edges added and removed')
ok(diffDefinitions(a, a).changed.length === 0, 'no change')
console.log('versions ok')
