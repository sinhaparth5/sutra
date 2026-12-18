import { createFileRoute, useNavigate } from '@tanstack/react-router'
import { Download, Pencil, Plus, Trash2, Upload } from 'lucide-react'
import { useRef, useState } from 'react'
import { toast } from 'sonner'

import { Page } from '@/components/page'
import { TableDialog } from '@/components/table-dialog'
import { Button } from '@/components/ui/button'
import {
  Dialog,
  DialogClose,
  DialogContent,
  DialogDescription,
  DialogFooter,
  DialogHeader,
  DialogTitle,
} from '@/components/ui/dialog'
import { Switch } from '@/components/ui/switch'
import { Table, TableBody, TableCell, TableHead, TableHeader, TableRow } from '@/components/ui/table'
import { api, type DataRow, type DataTableColumn } from '@/lib/api'
import { dataTableQuery, useDataRows, useDataTable, useDataTableMutation } from '@/lib/queries'
import { csvRows, fromText, toCsv, toText } from '@/lib/tables'

export const Route = createFileRoute('/tables/$tableId')({
  loader: ({ context, params }) =>
    context.queryClient.ensureQueryData(dataTableQuery(params.tableId)).catch(() => {}),
  head: () => ({ meta: [{ title: 'Data table · sutra' }] }),
  component: TablePage,
})

async function allRows(id: string) {
  const out: DataRow[] = []
  let cursor: string | undefined
  do {
    const page = await api.dataRows(id, { cursor, limit: 200 })
    out.push(...page.items)
    cursor = page.nextCursor ?? undefined
  } while (cursor)
  return out
}

function download(name: string, text: string) {
  const a = document.createElement('a')
  a.href = URL.createObjectURL(new Blob([text], { type: 'text/csv' }))
  a.download = name
  a.click()
  URL.revokeObjectURL(a.href)
}

function TablePage() {
  const { tableId } = Route.useParams()
  const { data: table, error } = useDataTable(tableId)
  const rows = useDataRows(tableId)
  const [editing, setEditing] = useState(false)
  const [deleting, setDeleting] = useState(false)
  const file = useRef<HTMLInputElement>(null)
  const navigate = useNavigate()
  const insert = useDataTableMutation((r: Record<string, unknown>[]) => api.insertDataRows(tableId, r))
  const update = useDataTableMutation((id: number, v: Record<string, unknown>) =>
    api.updateDataRow(tableId, id, v),
  )
  const remove = useDataTableMutation((id: number) => api.deleteDataRow(tableId, id))
  const drop = useDataTableMutation(() => api.deleteDataTable(tableId))

  if (error) return <Page title="Data table" description={error.message} />
  if (!table) return null
  const items = rows.data?.pages.flatMap((p) => p.items) ?? []

  const importCsv = async (f: File) => {
    const parsed = csvRows(table.columns, await f.text())
    if (typeof parsed === 'string') return void toast.error(parsed)
    insert.mutate([parsed], { onSuccess: (r) => toast.success(`Imported ${r.items.length} rows`) })
  }

  return (
    <Page
      title={table.name}
      description={`${table.rowCount} ${table.rowCount === 1 ? 'row' : 'rows'}`}
      actions={
        <>
          <Button size="sm" onClick={() => insert.mutate([[{}]])}>
            <Plus /> Add row
          </Button>
          <Button size="sm" variant="outline" onClick={() => file.current?.click()}>
            <Upload /> Import CSV
          </Button>
          <input
            ref={file}
            type="file"
            accept=".csv,text/csv"
            aria-label="CSV file"
            className="hidden"
            onChange={(e) => {
              const f = e.target.files?.[0]
              e.target.value = ''
              if (f) void importCsv(f)
            }}
          />
          <Button
            size="sm"
            variant="outline"
            onClick={() =>
              void allRows(tableId)
                .then((r) => download(`${table.name}.csv`, toCsv(table.columns, r)))
                .catch((e: Error) => toast.error(e.message))
            }
          >
            <Download /> Export CSV
          </Button>
          <Button size="sm" variant="outline" onClick={() => setEditing(true)}>
            <Pencil /> Columns
          </Button>
          <Button size="sm" variant="ghost" aria-label="Delete table" onClick={() => setDeleting(true)}>
            <Trash2 />
          </Button>
        </>
      }
    >
      <Table>
        <TableHeader>
          <TableRow>
            <TableHead className="w-0">id</TableHead>
            {table.columns.map((c) => (
              <TableHead key={c.name}>
                {c.name}{' '}
                <span className="font-mono text-[10px] text-muted-foreground">
                  {c.type}
                  {c.unique && ' · unique'}
                </span>
              </TableHead>
            ))}
            <TableHead className="w-0" />
          </TableRow>
        </TableHeader>
        <TableBody>
          {items.map((r) => (
            <TableRow key={r.id}>
              <TableCell className="font-mono text-xs text-muted-foreground">{r.id}</TableCell>
              {table.columns.map((c) => (
                <TableCell key={c.name} className="p-1">
                  <Cell col={c} value={r[c.name]} onSave={(v) => update.mutate([r.id, { [c.name]: v }])} />
                </TableCell>
              ))}
              <TableCell>
                <Button
                  variant="ghost"
                  size="icon-xs"
                  aria-label={`Delete row ${r.id}`}
                  onClick={() => remove.mutate([r.id])}
                >
                  <Trash2 />
                </Button>
              </TableCell>
            </TableRow>
          ))}
          {!items.length && (
            <TableRow>
              <TableCell
                colSpan={table.columns.length + 2}
                className="py-8 text-center text-muted-foreground"
              >
                No rows yet. Add one, import a CSV, or let a workflow write here.
              </TableCell>
            </TableRow>
          )}
        </TableBody>
      </Table>
      {rows.hasNextPage && (
        <Button variant="outline" size="sm" className="self-center" onClick={() => void rows.fetchNextPage()}>
          Load more
        </Button>
      )}
      <TableDialog open={editing} onOpenChange={setEditing} table={table} />
      <Dialog open={deleting} onOpenChange={setDeleting}>
        <DialogContent>
          <DialogHeader>
            <DialogTitle>Delete {table.name}?</DialogTitle>
            <DialogDescription>
              Its {table.rowCount} rows go too, and Data Table nodes using it will fail.
            </DialogDescription>
          </DialogHeader>
          <DialogFooter>
            <DialogClose asChild>
              <Button variant="outline">Cancel</Button>
            </DialogClose>
            <Button
              variant="destructive"
              disabled={drop.isPending}
              onClick={() => drop.mutate([], { onSuccess: () => void navigate({ to: '/tables' }) })}
            >
              Delete
            </Button>
          </DialogFooter>
        </DialogContent>
      </Dialog>
    </Page>
  )
}

/** One value, edited in place: saved on Enter or blur when changed, Escape reverts. */
function Cell(props: { col: DataTableColumn; value: unknown; onSave: (v: unknown) => void }) {
  const label = `${props.col.name} value`
  if (props.col.type === 'boolean')
    return <Switch aria-label={label} checked={props.value === true} onCheckedChange={props.onSave} />
  const text = toText(props.value)
  return (
    <input
      key={text} // a saved or refreshed value resets the field
      aria-label={label}
      defaultValue={text}
      placeholder="null"
      className="h-7 w-full min-w-24 rounded-md border border-transparent bg-transparent px-2 text-sm outline-none placeholder:text-muted-foreground/50 hover:border-input focus-visible:border-ring focus-visible:ring-2 focus-visible:ring-ring/50"
      onKeyDown={(e) => {
        if (e.key === 'Enter') e.currentTarget.blur()
        if (e.key === 'Escape') {
          e.currentTarget.value = text
          e.currentTarget.blur()
        }
      }}
      onBlur={(e) => {
        if (e.currentTarget.value !== text) props.onSave(fromText(props.col, e.currentTarget.value))
      }}
    />
  )
}
