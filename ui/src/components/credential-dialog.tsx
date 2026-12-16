import { useQueryClient } from '@tanstack/react-query'
import { FlaskConical, Link2 } from 'lucide-react'
import { useState } from 'react'
import { toast } from 'sonner'

import { Button } from '@/components/ui/button'
import {
  Dialog,
  DialogContent,
  DialogDescription,
  DialogFooter,
  DialogHeader,
  DialogTitle,
} from '@/components/ui/dialog'
import { Input } from '@/components/ui/input'
import { api, type Credential } from '@/lib/api'
import { initial, payload } from '@/lib/credentials'
import { labelize } from '@/lib/params'
import { keys, useCredentialTypes, useSaveCredential } from '@/lib/queries'

const select =
  'h-8 rounded-lg border border-input bg-transparent px-2 text-sm dark:bg-input/30 disabled:opacity-60'

/** Opens the provider's consent page in a popup; the list refreshes once the popup closes. */
export function useConnect() {
  const qc = useQueryClient()
  return async (id: string) => {
    // Opened inside the click, before the await, so the browser doesn't block it as a popup.
    const w = window.open('', 'sutra-oauth2', 'popup,width=520,height=700')
    try {
      const { url } = await api.oauth2AuthUrl(id, `${location.origin}/oauth2/callback`)
      if (!w) return void (location.href = url)
      w.location.href = url
      const t = setInterval(() => {
        if (!w.closed) return
        clearInterval(t)
        void qc.invalidateQueries({ queryKey: keys.credentials })
      }, 500)
    } catch (e) {
      w?.close()
      toast.error('Could not start OAuth2', { description: e instanceof Error ? e.message : '' })
    }
  }
}

/**
 * Create (no `credential`) or edit. Secret fields are password inputs that start empty: the
 * server never sends them back, and a blank one on edit keeps the stored value.
 */
export function CredentialDialog(props: {
  open: boolean
  onOpenChange: (open: boolean) => void
  credential?: Credential
  /** Create only: fixes the type (the inspector's "Create new"). */
  type?: string
  onSaved?: (c: Credential) => void
}) {
  return (
    <Dialog open={props.open} onOpenChange={props.onOpenChange}>
      <DialogContent>
        {/* Remounted per open, so the form starts from the credential each time. */}
        {props.open && <Form {...props} />}
      </DialogContent>
    </Dialog>
  )
}

function Form(props: Parameters<typeof CredentialDialog>[0]) {
  const c = props.credential
  const types = useCredentialTypes().data ?? []
  const save = useSaveCredential()
  const connect = useConnect()
  const [name, setName] = useState(c?.name ?? '')
  const [typeName, setTypeName] = useState(c?.type ?? props.type ?? 'bearerToken')
  const type = types.find((t) => t.type === typeName)
  const [values, setValues] = useState<Record<string, string>>({})
  const [testing, setTesting] = useState(false)
  // Field values fall back to the form's start values until the user types.
  const start = type ? initial(type, c) : {}
  const value = (k: string) => values[k] ?? start[k] ?? ''

  const submit = () => {
    if (!type) return
    const data = payload(type, { ...start, ...values }, !!c)
    save.mutate(
      { id: c?.id, name, type: type.type, data },
      {
        onSuccess: (saved) => {
          toast.success(`Saved ${saved.name}`)
          props.onSaved?.(saved)
          props.onOpenChange(false)
        },
      },
    )
  }
  const test = async () => {
    if (!c) return
    setTesting(true)
    try {
      const r = await api.testCredential(c.id)
      ;(r.ok ? toast.success : toast.error)(r.message)
    } catch (e) {
      toast.error('Test failed', { description: e instanceof Error ? e.message : '' })
    } finally {
      setTesting(false)
    }
  }

  return (
    <form
      className="flex flex-col gap-4"
      onSubmit={(e) => {
        e.preventDefault()
        submit()
      }}
    >
      <DialogHeader>
        <DialogTitle>{c ? `Edit ${c.name}` : 'New credential'}</DialogTitle>
        <DialogDescription>
          Encrypted at rest. Secret values are never shown again
          {c ? ': leave one blank to keep it.' : '.'}
        </DialogDescription>
      </DialogHeader>
      <label className="flex flex-col gap-1.5 text-xs font-medium">
        Name
        <Input required value={name} onChange={(e) => setName(e.target.value)} />
      </label>
      <label className="flex flex-col gap-1.5 text-xs font-medium">
        Type
        <select
          className={select}
          value={typeName}
          disabled={!!c || !!props.type}
          onChange={(e) => {
            setTypeName(e.target.value)
            setValues({})
          }}
        >
          {types.map((t) => (
            <option key={t.type} value={t.type}>
              {t.type}
            </option>
          ))}
        </select>
      </label>
      {type?.fields.map((f) => (
        <label key={f.name} className="flex flex-col gap-1.5 text-xs font-medium">
          {labelize(f.name)}
          <Input
            type={f.secret ? 'password' : 'text'}
            autoComplete={f.secret ? 'new-password' : 'off'}
            placeholder={f.secret && c?.data[f.name] ? 'Set (leave blank to keep)' : undefined}
            value={value(f.name)}
            onChange={(e) => setValues((v) => ({ ...v, [f.name]: e.target.value }))}
          />
        </label>
      ))}
      {typeName === 'oauth2' && (
        <p className="text-xs text-muted-foreground">
          Register <code>{location.origin}/oauth2/callback</code> as the redirect URI with the provider, save,
          then Connect.
        </p>
      )}
      <DialogFooter>
        {c && (
          <Button type="button" variant="outline" disabled={testing} onClick={() => void test()}>
            <FlaskConical /> Test
          </Button>
        )}
        {c?.type === 'oauth2' && (
          <Button type="button" variant="outline" onClick={() => void connect(c.id)}>
            <Link2 /> Connect
          </Button>
        )}
        <Button type="submit" disabled={save.isPending || !type || !name}>
          Save
        </Button>
      </DialogFooter>
    </form>
  )
}
