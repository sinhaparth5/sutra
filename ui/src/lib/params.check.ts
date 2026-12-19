// Run: pnpm dlx --allow-build=esbuild tsx src/lib/params.check.ts
import {
  ancestors,
  exprFor,
  blank,
  isExpr,
  itemsOf,
  kindOf,
  labelize,
  segments,
  setKey,
  toExpr,
} from './params'

const eq = (a: unknown, b: unknown) => {
  if (JSON.stringify(a) !== JSON.stringify(b)) throw new Error(`params check failed: ${JSON.stringify(a)}`)
}

eq(kindOf({ type: 'string', editor: 'javascript' }), 'code')
eq(kindOf({ enum: ['a'] }), 'options')
eq(kindOf({ type: 'integer', minimum: 0 }), 'number')
eq(kindOf({ type: 'object' }), 'keyValue')
eq(kindOf({ type: 'object', properties: {} }), 'group')
eq(kindOf({}), 'json')
eq(itemsOf({ type: 'array' }), { type: 'string' })
eq([blank({ type: 'string' }), blank({ type: 'object', properties: {} }), blank({})], ['', {}, null])

eq(isExpr('a {{ $json.x }}'), true)
eq(isExpr('plain'), false)
eq([toExpr(undefined), toExpr('s'), toExpr(3), toExpr({ a: 1 })], ['', 's', '{{ 3 }}', '{{ {"a":1} }}'])
eq(segments('a {{ x }}b{{ y'), [
  { expr: false, text: 'a ' },
  { expr: true, text: '{{ x }}' },
  { expr: false, text: 'b{{ y' },
])

eq(setKey({ a: 1, b: 2 }, 'a', undefined), { b: 2 })
eq(setKey({ a: 1 }, 'b', false), { a: 1, b: false })
eq(labelize('responseMode'), 'Response mode')
eq(labelize('url'), 'Url')
eq(labelize('exposeViaMcp'), 'Expose via MCP')

eq(exprFor(['user', 'id']), '{{ $json.user.id }}')
eq(exprFor(['a b', 0, 'x']), '{{ $json["a b"][0].x }}')
eq(exprFor(['id'], 'Fetch "x"'), '{{ $node["Fetch \\"x\\""].json.id }}')
// a → b → d, c → d, d → b (cycle) : nearest first, each once, never itself
const edges = [
  { source: 'a', target: 'b' },
  { source: 'b', target: 'd' },
  { source: 'c', target: 'd' },
  { source: 'd', target: 'b' },
]
eq(ancestors('d', edges), ['b', 'c', 'a'])
eq(ancestors('a', edges), [])

console.log('params ok')
