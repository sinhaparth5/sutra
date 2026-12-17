// Run: pnpm dlx --allow-build=esbuild tsx src/lib/password.check.ts
import { strength } from './password'

const cases: [string, number][] = [
  ['', 0],
  ['short1!', 0],
  ['abcdefgh', 1],
  ['abcdefghijkl', 2],
  ['Abcdefgh1jkl', 3],
  ['correct horse battery', 3],
  ['Correct-Horse-Battery-9', 4],
]
for (const [pw, want] of cases)
  if (strength(pw) !== want)
    throw new Error(`strength(${JSON.stringify(pw)}) = ${strength(pw)}, want ${want}`)
console.log('password check ok')
