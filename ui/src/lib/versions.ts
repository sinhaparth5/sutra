import type { Definition } from './api'

type DefNode = Definition['nodes'][number]
export type ParamChange = { key: string; from: unknown; to: unknown }
export type VersionDiff = {
  added: DefNode[]
  removed: DefNode[]
  changed: { node: DefNode; changes: ParamChange[] }[]
  edges: { added: number; removed: number }
}

const same = (a: unknown, b: unknown) => JSON.stringify(a) === JSON.stringify(b)
const edgeKey = (e: Definition['edges'][number]) => `${e.source}:${e.sourcePort}>${e.target}:${e.targetPort}`

/** What going from `from` to `to` adds, removes and changes. Moving a node is not a change. */
export function diffDefinitions(from: Definition, to: Definition): VersionDiff {
  const before = new Map(from.nodes.map((n) => [n.id, n]))
  const after = new Map(to.nodes.map((n) => [n.id, n]))
  const changed: VersionDiff['changed'] = []
  for (const n of to.nodes) {
    const o = before.get(n.id)
    if (!o) continue
    const changes: ParamChange[] = []
    const fields = new Set([...Object.keys(o), ...Object.keys(n)])
    for (const k of fields) {
      if (k === 'id' || k === 'position' || k === 'parameters') continue
      const a = (o as Record<string, unknown>)[k]
      const b = (n as Record<string, unknown>)[k]
      if (!same(a, b)) changes.push({ key: k, from: a, to: b })
    }
    const pa = (o.parameters ?? {}) as Record<string, unknown>
    const pb = (n.parameters ?? {}) as Record<string, unknown>
    for (const k of new Set([...Object.keys(pa), ...Object.keys(pb)]))
      if (!same(pa[k], pb[k])) changes.push({ key: `parameters.${k}`, from: pa[k], to: pb[k] })
    if (changes.length) changed.push({ node: n, changes })
  }
  const ea = new Set(from.edges.map(edgeKey))
  const eb = new Set(to.edges.map(edgeKey))
  return {
    added: to.nodes.filter((n) => !before.has(n.id)),
    removed: from.nodes.filter((n) => !after.has(n.id)),
    changed,
    edges: {
      added: [...eb].filter((k) => !ea.has(k)).length,
      removed: [...ea].filter((k) => !eb.has(k)).length,
    },
  }
}
