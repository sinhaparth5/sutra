// Run: pnpm dlx --allow-build=esbuild tsx src/lib/params.check.ts
import { blank, isExpr, itemsOf, kindOf, labelize, segments, setKey, toExpr } from './params'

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

console.log('params ok')
