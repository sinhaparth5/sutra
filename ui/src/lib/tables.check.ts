// Run: pnpm dlx --allow-build=esbuild tsx src/lib/tables.check.ts

import type { DataTableColumn } from './api'
import { csvRows, parseCsv, toCsv } from './tables'

const eq = (a: unknown, b: unknown, what = '') => {
  if (JSON.stringify(a) !== JSON.stringify(b))
    throw new Error(`tables check failed ${what}: ${JSON.stringify(a)}`)
}

eq(parseCsv('a,b\r\n1,"x, ""y""\nz"\n\n2,\n'), [
  ['a', 'b'],
  ['1', 'x, "y"\nz'],
  ['2', ''],
])
eq(parseCsv('a'), [['a']])

const cols: DataTableColumn[] = [
  { name: 'guid', type: 'string', unique: true },
  { name: 'meta', type: 'json' },
]
const rows = [
  { id: 1, createdAt: '', updatedAt: '', guid: 'a,"b"', meta: { k: [1] } },
  { id: 2, createdAt: '', updatedAt: '', guid: 'c', meta: null },
]
const csv = toCsv(cols, rows)
eq(csv, 'guid,meta\r\n"a,""b""","{""k"":[1]}"\r\nc,\r\n')
// Round trip: what we export imports back to the same values.
eq(csvRows(cols, csv), [
  { guid: 'a,"b"', meta: { k: [1] } },
  { guid: 'c', meta: null },
])
eq(csvRows(cols, 'guid,nope\n1,2'), '"nope" is not a column of this table.')
console.log('tables ok')
