import type { DataRow, DataTableColumn } from './api'

/** RFC 4180 CSV: quoted fields may hold commas, quotes ("") and newlines; CRLF or LF rows. */
export function parseCsv(text: string): string[][] {
  const rows: string[][] = []
  let row: string[] = []
  let field = ''
  let quoted = false
  const endField = () => {
    row.push(field)
    field = ''
  }
  for (let i = 0; i < text.length; i++) {
    const c = text[i]
    if (quoted) {
      if (c !== '"') field += c
      else if (text[i + 1] === '"') field += text[++i]
      else quoted = false
    } else if (c === '"') quoted = true
    else if (c === ',') endField()
    else if (c === '\n' || c === '\r') {
      if (c === '\r' && text[i + 1] === '\n') i++
      endField()
      rows.push(row)
      row = []
    } else field += c
  }
  if (field || row.length) {
    endField()
    rows.push(row)
  }
  return rows.filter((r) => r.some((f) => f !== ''))
}

const cell = (v: unknown) => {
  const s = v == null ? '' : typeof v === 'object' ? JSON.stringify(v) : String(v)
  return /[",\n\r]/.test(s) ? `"${s.replaceAll('"', '""')}"` : s
}

/** A header of column names, then one line per row. */
export const toCsv = (columns: DataTableColumn[], rows: DataRow[]) =>
  [columns.map((c) => cell(c.name)), ...rows.map((r) => columns.map((c) => cell(r[c.name])))]
    .map((l) => l.join(','))
    .join('\r\n') + '\r\n'

/**
 * Typed text as a value of `col`: empty is null; json columns parse when they can. Numbers and
 * booleans go as text, which the server converts (and rejects when it can't).
 */
export function fromText(col: DataTableColumn, text: string): unknown {
  if (text === '') return null
  if (col.type !== 'json') return text
  try {
    return JSON.parse(text)
  } catch {
    return text
  }
}

/** A value as editable text: the inverse of fromText. */
export const toText = (v: unknown) => (v == null ? '' : typeof v === 'object' ? JSON.stringify(v) : String(v))

/** CSV rows (header first) as row values, or an error naming the first unknown header. */
export function csvRows(columns: DataTableColumn[], text: string): Record<string, unknown>[] | string {
  const [header, ...lines] = parseCsv(text)
  if (!header) return 'The file is empty.'
  const cols = header.map((h) => columns.find((c) => c.name === h.trim()))
  const bad = header.find((_, i) => !cols[i])
  if (bad !== undefined) return `"${bad}" is not a column of this table.`
  return lines.map((l) => Object.fromEntries(cols.map((c, i) => [c!.name, fromText(c!, l[i] ?? '')])))
}
