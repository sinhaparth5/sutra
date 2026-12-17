import { createFileRoute, Link } from '@tanstack/react-router'
import { Link2, Pencil, Plus, Trash2 } from 'lucide-react'
import { useState } from 'react'

import { CredentialDialog, useConnect } from '@/components/credential-dialog'
import { Page } from '@/components/page'
import { Badge } from '@/components/ui/badge'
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
import { Table, TableBody, TableCell, TableHead, TableHeader, TableRow } from '@/components/ui/table'
import type { Credential } from '@/lib/api'
import { oauthStatus } from '@/lib/credentials'
import { relative } from '@/lib/format'
import { credentialsQuery, useCredentials, useDeleteCredential } from '@/lib/queries'
import { useNow } from '@/lib/use-now'

import secure from '@/assets/illustrations/secure-server.svg?raw'
import { EmptyState } from '@/components/illustration'

export const Route = createFileRoute('/credentials')({
  loader: ({ context }) => context.queryClient.ensureQueryData(credentialsQuery()).catch(() => {}),
  head: () => ({ meta: [{ title: 'Credentials · sutra' }] }),
  component: CredentialsPage,
})

function CredentialsPage() {
  const now = useNow()
  const { data = [], error } = useCredentials()
  const connect = useConnect()
  const [editing, setEditing] = useState<{ c?: Credential; open: boolean }>({ open: false })
  const [deleting, setDeleting] = useState<{ c?: Credential; open: boolean }>({ open: false })

  return (
    <Page
      title="Credentials"
      description="Encrypted secrets used by integration nodes."
      actions={
        <Button size="sm" onClick={() => setEditing({ open: true })}>
          <Plus /> New credential
        </Button>
      }
    >
      {error ? (
        <p className="text-sm text-destructive">{error.message}</p>
      ) : (
        <Table>
          <TableHeader>
            <TableRow>
              <TableHead>Name</TableHead>
              <TableHead>Type</TableHead>
              <TableHead>Used by</TableHead>
              <TableHead>Updated</TableHead>
              <TableHead className="w-0" />
            </TableRow>
          </TableHeader>
          <TableBody>
            {data.map((c) => {
              const status = oauthStatus(c, now)
              const n = c.usedBy?.length ?? 0
              return (
                <TableRow key={c.id}>
                  <TableCell className="font-medium">{c.name}</TableCell>
                  <TableCell>
                    <span className="font-mono text-xs">{c.type}</span>
                    {status && (
                      <Badge variant={status === 'connected' ? 'secondary' : 'destructive'} className="ml-2">
                        {status}
                      </Badge>
                    )}
                  </TableCell>
                  <TableCell title={c.usedBy?.map((w) => w.name).join(', ')}>
                    {n} {n === 1 ? 'workflow' : 'workflows'}
                  </TableCell>
                  <TableCell className="text-muted-foreground">{relative(c.updatedAt, now)}</TableCell>
                  <TableCell className="flex gap-1">
                    {status && (
                      <Button variant="ghost" size="xs" onClick={() => void connect(c.id)}>
                        <Link2 /> Connect
                      </Button>
                    )}
                    <Button
                      variant="ghost"
                      size="icon-xs"
                      aria-label={`Edit ${c.name}`}
                      onClick={() => setEditing({ c, open: true })}
                    >
                      <Pencil />
                    </Button>
                    <Button
                      variant="ghost"
                      size="icon-xs"
                      aria-label={`Delete ${c.name}`}
                      onClick={() => setDeleting({ c, open: true })}
                    >
                      <Trash2 />
                    </Button>
                  </TableCell>
                </TableRow>
              )
            })}
            {!data.length && (
              <TableRow>
                <TableCell colSpan={5} className="p-0">
                  <EmptyState
                    svg={secure}
                    title="No credentials yet"
                    className="border-0 bg-transparent"
                    action={
                      <Button onClick={() => setEditing({ open: true })}>
                        <Plus /> New credential
                      </Button>
                    }
                  >
                    API keys, passwords and OAuth2 connections, encrypted at rest. Nodes pick them by name, so
                    secrets never sit in a workflow.
                  </EmptyState>
                </TableCell>
              </TableRow>
            )}
          </TableBody>
        </Table>
      )}
      <CredentialDialog
        open={editing.open}
        credential={editing.c}
        onOpenChange={(open) => setEditing((e) => ({ ...e, open }))}
      />
      <Dialog open={deleting.open} onOpenChange={(open) => setDeleting((d) => ({ ...d, open }))}>
        <DialogContent>
          <DeleteBody c={deleting.c} done={() => setDeleting((d) => ({ ...d, open: false }))} />
        </DialogContent>
      </Dialog>
    </Page>
  )
}

/** Names every workflow still using the credential: their nodes fail once it's gone. */
function DeleteBody({ c, done }: { c?: Credential; done: () => void }) {
  const del = useDeleteCredential()
  const used = c?.usedBy ?? []
  return (
    <>
      <DialogHeader>
        <DialogTitle>Delete {c?.name}?</DialogTitle>
        <DialogDescription>
          {used.length
            ? `${used.length} ${used.length === 1 ? 'workflow uses' : 'workflows use'} it; their nodes will fail until you pick another credential:`
            : 'No workflow uses it.'}
        </DialogDescription>
      </DialogHeader>
      {!!used.length && (
        <ul className="list-disc pl-5 text-sm">
          {used.map((w) => (
            <li key={w.id}>
              <Link to="/workflows/$workflowId" params={{ workflowId: w.id }} className="underline">
                {w.name}
              </Link>
            </li>
          ))}
        </ul>
      )}
      <DialogFooter>
        <DialogClose asChild>
          <Button variant="outline">Cancel</Button>
        </DialogClose>
        <Button
          variant="destructive"
          disabled={!c || del.isPending}
          onClick={() => c && del.mutate(c.id, { onSuccess: done })}
        >
          Delete
        </Button>
      </DialogFooter>
    </>
  )
}
