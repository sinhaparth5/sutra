import { Plus, Trash2 } from 'lucide-react'
import { useState } from 'react'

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
import { Input } from '@/components/ui/input'
import { Switch } from '@/components/ui/switch'
import { api, type DataTable, type DataTableColumn } from '@/lib/api'
import { useDataTableMutation } from '@/lib/queries'

const TYPES: DataTableColumn['type'][] = ['string', 'number', 'boolean', 'date', 'json']

/** Create a data table (no `table`) or rename it and change its columns. */
export function TableDialog(props: {
  open: boolean
  onOpenChange: (open: boolean) => void
  table?: DataTable
  onSaved?: (t: DataTable) => void
}) {
  return (
    <Dialog open={props.open} onOpenChange={props.onOpenChange}>
      <DialogContent className="sm:max-w-lg">
        {/* Remounted per open, so the form starts from the table as it is now. */}
        {props.open && <Form {...props} />}
      </DialogContent>
    </Dialog>
  )
}

function Form(props: Parameters<typeof TableDialog>[0]) {
  const [name, setName] = useState(props.table?.name ?? '')
  const [columns, setColumns] = useState<DataTableColumn[]>(
    props.table?.columns ?? [{ name: '', type: 'string' }],
  )
  const save = useDataTableMutation((n: string, c: DataTableColumn[]) =>
    props.table
      ? api.updateDataTable(props.table.id, { name: n, columns: c })
      : api.createDataTable({ name: n, columns: c }),
  )
  const set = (i: number, patch: Partial<DataTableColumn>) =>
    setColumns((cs) =>
      cs.map((c, k) => (k === i ? { ...c, ...patch } : patch.unique ? { name: c.name, type: c.type } : c)),
    )
  return (
    <form
      className="flex flex-col gap-4"
      onSubmit={(e) => {
        e.preventDefault()
        save.mutate([name.trim(), columns.filter((c) => c.name.trim())], {
          onSuccess: (t) => {
            props.onSaved?.(t)
            props.onOpenChange(false)
          },
        })
      }}
    >
      <DialogHeader>
        <DialogTitle>{props.table ? `Edit ${props.table.name}` : 'New data table'}</DialogTitle>
        <DialogDescription>
          Workflows read and write it with the Data Table node. A unique column is what upsert and fast
          lookups match on.
        </DialogDescription>
      </DialogHeader>
      <label className="flex flex-col gap-1.5 text-xs font-medium">
        Name
        <Input aria-label="Table name" value={name} onChange={(e) => setName(e.target.value)} required />
      </label>
      <div className="flex flex-col gap-2">
        <span className="text-xs font-medium">Columns</span>
        {columns.map((c, i) => (
          <div key={i} className="flex items-center gap-2">
            <Input
              aria-label={`Column ${i + 1} name`}
              placeholder="name"
              value={c.name}
              onChange={(e) => set(i, { name: e.target.value })}
            />
            <select
              aria-label={`Column ${i + 1} type`}
              value={c.type}
              onChange={(e) => set(i, { type: e.target.value as DataTableColumn['type'] })}
              className="h-8 rounded-lg border border-input bg-transparent px-2 text-sm outline-none focus-visible:border-ring focus-visible:ring-3 focus-visible:ring-ring/50 dark:bg-input/30"
            >
              {TYPES.map((t) => (
                <option key={t}>{t}</option>
              ))}
            </select>
            <label className="flex items-center gap-1.5 text-xs">
              <Switch
                aria-label={`Column ${i + 1} unique`}
                checked={!!c.unique}
                onCheckedChange={(u) => set(i, u ? { unique: true } : { unique: undefined })}
              />
              unique
            </label>
            <Button
              type="button"
              variant="ghost"
              size="icon-xs"
              aria-label={`Remove column ${i + 1}`}
              onClick={() => setColumns((cs) => cs.filter((_, k) => k !== i))}
            >
              <Trash2 />
            </Button>
          </div>
        ))}
        <Button
          type="button"
          variant="outline"
          size="sm"
          className="self-start"
          onClick={() => setColumns((cs) => [...cs, { name: '', type: 'string' }])}
        >
          <Plus /> Add column
        </Button>
        {props.table && (
          <p className="text-xs text-muted-foreground">
            Removing a column hides its values; changing a type does not convert existing ones.
          </p>
        )}
      </div>
      <DialogFooter>
        <DialogClose asChild>
          <Button type="button" variant="outline">
            Cancel
          </Button>
        </DialogClose>
        <Button type="submit" disabled={!name.trim() || save.isPending}>
          {props.table ? 'Save' : 'Create'}
        </Button>
      </DialogFooter>
    </form>
  )
}
