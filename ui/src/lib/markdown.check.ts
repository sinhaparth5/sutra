// Run: pnpm dlx --allow-build=esbuild tsx src/lib/markdown.check.ts
import { inline, markdown } from './markdown'

const eq = (a: unknown, b: unknown, what: string) => {
  if (JSON.stringify(a) !== JSON.stringify(b))
    throw new Error(`markdown check failed: ${what}\n${JSON.stringify(a)}\n!= ${JSON.stringify(b)}`)
}

eq(
  inline('a **b** `c` [d](https://e.f) _g_ x*y snake_case_name'),
  [
    { t: 'text', v: 'a ' },
    { t: 'b', v: 'b' },
    { t: 'text', v: ' ' },
    { t: 'code', v: 'c' },
    { t: 'text', v: ' ' },
    { t: 'a', v: 'd', href: 'https://e.f' },
    { t: 'text', v: ' ' },
    { t: 'i', v: 'g' },
    { t: 'text', v: ' x*y snake_case_name' },
  ],
  'inline marks',
)
eq(inline('[x](javascript:alert(1))'), [{ t: 'text', v: '[x](javascript:alert(1))' }], 'no js links')
eq(
  markdown('# Title\nline one\nline two\n\n- a\n- b\n1. c\n\nend'),
  [
    { t: 'h', v: [{ t: 'text', v: 'Title' }] },
    { t: 'p', v: [{ t: 'text', v: 'line one line two' }] },
    { t: 'ul', items: [[{ t: 'text', v: 'a' }], [{ t: 'text', v: 'b' }]] },
    { t: 'ol', items: [[{ t: 'text', v: 'c' }]] },
    { t: 'p', v: [{ t: 'text', v: 'end' }] },
  ],
  'blocks',
)
console.log('markdown check passed')
