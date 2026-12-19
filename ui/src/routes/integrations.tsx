import { createFileRoute } from '@tanstack/react-router'
import { Search } from 'lucide-react'
import { useState } from 'react'

import { NodeIcon } from '@/components/node-icon'
import { Page } from '@/components/page'
import { Badge } from '@/components/ui/badge'
import { Input } from '@/components/ui/input'
import { Table, TableBody, TableCell, TableHead, TableHeader, TableRow } from '@/components/ui/table'
import { labelOf } from '@/lib/graph'
import { nodeTypesQuery, useNodeTypes } from '@/lib/queries'

import connected from '@/assets/illustrations/iso-connected.svg?raw'
import { EmptyState } from '@/components/illustration'

export const Route = createFileRoute('/integrations')({
  loader: ({ context }) => context.queryClient.ensureQueryData(nodeTypesQuery()),
  head: () => ({ meta: [{ title: 'Integrations · sutra' }] }),
  component: IntegrationsPage,
})

const sourceLabel = { builtin: 'built-in', manifest: 'manifest', custom: 'custom' } as const

function IntegrationsPage() {
  const { data = [] } = useNodeTypes()
  const [q, setQ] = useState('')
  const rows = data.filter((t) =>
    `${t.type} ${t.displayName ?? ''} ${t.category ?? ''}`.toLowerCase().includes(q.toLowerCase()),
  )
  return (
    <Page title="Integrations" description={`${data.length} node types available to workflows.`}>
      <div className="relative">
        <Search className="pointer-events-none absolute top-1/2 left-2.5 size-4 -translate-y-1/2 text-muted-foreground" />
        <Input
          value={q}
          onChange={(e) => setQ(e.target.value)}
          placeholder="Search node types"
          aria-label="Search node types"
          className="h-8 w-64 pl-8"
        />
      </div>
      <Table>
        <TableHeader>
          <TableRow>
            <TableHead>Node</TableHead>
            <TableHead>Description</TableHead>
            <TableHead>Credential</TableHead>
            <TableHead>Source</TableHead>
          </TableRow>
        </TableHeader>
        <TableBody>
          {rows.map((t) => {
            return (
              <TableRow key={t.type}>
                <TableCell>
                  <div className="flex items-center gap-2">
                    <NodeIcon type={t.type} icon={t.icon} className="size-5 text-muted-foreground" />
                    <div>
                      <div className="font-medium">{t.displayName ?? labelOf(t.type)}</div>
                      <div className="font-mono text-xs text-muted-foreground">{t.type}</div>
                    </div>
                  </div>
                </TableCell>
                <TableCell className="max-w-md whitespace-normal text-muted-foreground">
                  {t.description}
                </TableCell>
                <TableCell className="font-mono text-xs">{t.credentialType}</TableCell>
                <TableCell>
                  <Badge variant={t.source === 'builtin' ? 'secondary' : 'outline'}>
                    {sourceLabel[t.source]}
                  </Badge>
                </TableCell>
              </TableRow>
            )
          })}
        </TableBody>
      </Table>
      {!rows.length && (
        <EmptyState svg={connected} title={`No node type matches “${q}”`}>
          New integrations are declarative manifests; see the node reference in the docs.
        </EmptyState>
      )}
    </Page>
  )
}
