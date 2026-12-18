import { createFileRoute, Link, useNavigate } from '@tanstack/react-router'
import { Plus } from 'lucide-react'
import { useState } from 'react'

import dataSvg from '@/assets/illustrations/data-processing.svg?raw'
import { EmptyState } from '@/components/illustration'
import { Page } from '@/components/page'
import { TableDialog } from '@/components/table-dialog'
import { Button } from '@/components/ui/button'
import { Table, TableBody, TableCell, TableHead, TableHeader, TableRow } from '@/components/ui/table'
import { relative } from '@/lib/format'
import { dataTablesQuery, useDataTables } from '@/lib/queries'
import { useNow } from '@/lib/use-now'

export const Route = createFileRoute('/tables/')({
  loader: ({ context }) => context.queryClient.ensureQueryData(dataTablesQuery()).catch(() => {}),
  head: () => ({ meta: [{ title: 'Data tables · sutra' }] }),
  component: TablesPage,
})

const size = (b: number) =>
  b < 1024 ? `${b} B` : b < 1 << 20 ? `${(b / 1024).toFixed(1)} KB` : `${(b / (1 << 20)).toFixed(1)} MB`

function TablesPage() {
  const now = useNow()
  const { data = [], error } = useDataTables()
  const [creating, setCreating] = useState(false)
  const navigate = useNavigate()
  const create = (
    <Button size="sm" onClick={() => setCreating(true)}>
      <Plus /> New table
    </Button>
  )
  return (
    <Page
      title="Data tables"
      description="State kept between runs: seen ids, counters, lookup lists."
      actions={create}
    >
      {error ? (
        <p className="text-sm text-destructive">{error.message}</p>
      ) : (
        <Table>
          <TableHeader>
            <TableRow>
              <TableHead>Name</TableHead>
              <TableHead>Columns</TableHead>
              <TableHead>Rows</TableHead>
              <TableHead>Size</TableHead>
              <TableHead>Updated</TableHead>
            </TableRow>
          </TableHeader>
          <TableBody>
            {data.map((t) => (
              <TableRow key={t.id}>
                <TableCell className="font-medium">
                  <Link to="/tables/$tableId" params={{ tableId: t.id }} className="hover:underline">
                    {t.name}
                  </Link>
                </TableCell>
                <TableCell className="text-muted-foreground">
                  {t.columns.map((c) => c.name).join(', ')}
                </TableCell>
                <TableCell>{t.rowCount}</TableCell>
                <TableCell className="text-muted-foreground">{size(t.bytes)}</TableCell>
                <TableCell className="text-muted-foreground">{relative(t.updatedAt, now)}</TableCell>
              </TableRow>
            ))}
            {!data.length && (
              <TableRow>
                <TableCell colSpan={5} className="p-0">
                  <EmptyState
                    svg={dataSvg}
                    title="No data tables yet"
                    className="border-0 bg-transparent"
                    action={create}
                  >
                    Tables live in sutra's own database. A Data Table node can skip items a workflow has
                    already seen, count things, or look values up.
                  </EmptyState>
                </TableCell>
              </TableRow>
            )}
          </TableBody>
        </Table>
      )}
      <TableDialog
        open={creating}
        onOpenChange={setCreating}
        onSaved={(t) => void navigate({ to: '/tables/$tableId', params: { tableId: t.id } })}
      />
    </Page>
  )
}
