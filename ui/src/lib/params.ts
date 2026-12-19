/** The subset of JSON Schema that /node-types uses for parameters. */
export type Schema = {
  type?: string
  enum?: unknown[]
  properties?: Record<string, Schema>
  items?: Schema
  required?: string[]
  editor?: string
  minimum?: number
  /** A manifest node's `credential`: the id of a credential of this type. */
  credentialType?: string
  /** "workflow": the id of a stored workflow, picked by name. */
  format?: string
}

export type Kind =
  'code' | 'string' | 'number' | 'boolean' | 'options' | 'list' | 'group' | 'keyValue' | 'json'

/** Which control edits a value of this schema; a schema that says nothing (`{}`) is free JSON. */
export function kindOf(s: Schema): Kind {
  if (s.editor) return 'code'
  if (s.enum) return 'options'
  if (s.type === 'string') return 'string'
  if (s.type === 'integer' || s.type === 'number') return 'number'
  if (s.type === 'boolean') return 'boolean'
  if (s.type === 'array') return 'list'
  if (s.type === 'object') return s.properties ? 'group' : 'keyValue'
  return 'json'
}

// ponytail: an array without `items` (executeCommand args) edits as a list of strings.
export const itemsOf = (s: Schema): Schema => s.items ?? { type: 'string' }

/** What "Add" puts in a list. */
export function blank(s: Schema): unknown {
  const k = kindOf(s)
  return k === 'string' ? '' : k === 'list' ? [] : k === 'group' || k === 'keyValue' ? {} : null
}

/** A string with {{ }} is resolved per item by the engine. */
export const isExpr = (v: unknown): v is string => typeof v === 'string' && v.includes('{{')

/** The value as expression text: strings as-is, anything else as one {{ }} returning it. */
export const toExpr = (v: unknown) =>
  v === undefined || v === null ? '' : typeof v === 'string' ? v : `{{ ${JSON.stringify(v)} }}`

/** "{{ }}" spans vs. literal text, for highlighting. Unclosed "{{" stays literal. */
export function segments(s: string) {
  // ponytail: non-greedy match, so a "}}" inside an expression's string literal ends it early;
  // highlighting only, the engine's parser decides what runs.
  return s.split(/(\{\{[\s\S]*?\}\})/).flatMap((text, i) => (text ? [{ expr: i % 2 === 1, text }] : []))
}

/** obj with key set, or removed when v is undefined (so cleared fields fall back to defaults). */
export function setKey<T extends Record<string, unknown>>(obj: T, key: string, v: unknown): T {
  const { [key]: _, ...rest } = obj
  return (v === undefined ? rest : { ...obj, [key]: v }) as T
}

/** "responseMode" → "Response mode". */
export const labelize = (key: string) => {
  const s = key
    .replace(/([a-z0-9])([A-Z])/g, '$1 $2')
    .toLowerCase()
    .replace(/\bmcp\b/, 'MCP')
  return s.charAt(0).toUpperCase() + s.slice(1)
}

/** `{{ $json.user.id }}` for a field of the direct input, `{{ $node["Fetch"].json.user.id }}` for another node's. */
export function exprFor(path: (string | number)[], node?: string) {
  const root = node === undefined ? '$json' : `$node[${JSON.stringify(node)}].json`
  const tail = path
    .map((k) =>
      typeof k === 'number' ? `[${k}]` : /^[A-Za-z_$][\w$]*$/.test(k) ? `.${k}` : `[${JSON.stringify(k)}]`,
    )
    .join('')
  return `{{ ${root}${tail} }}`
}

/** Nodes upstream of `id`, nearest first (breadth-first over edges, each once). */
export function ancestors(id: string, edges: { source: string; target: string }[]) {
  const out: string[] = []
  for (let q = [id]; q.length;) {
    const next: string[] = []
    for (const t of q)
      for (const e of edges)
        if (e.target === t && e.source !== id && !out.includes(e.source))
          (out.push(e.source), next.push(e.source))
    q = next
  }
  return out
}
