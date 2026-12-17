import { useQuery, useQueryClient } from '@tanstack/react-query'
import { createFileRoute } from '@tanstack/react-router'
import { Link2, Mail, Monitor, Moon, Send, Sun } from 'lucide-react'
import { useTheme } from 'next-themes'
import { useState, type FormEvent, type ReactNode } from 'react'
import { toast } from 'sonner'

import adjust from '@/assets/illustrations/adjust-settings.svg?raw'
import { Field, PasswordInput } from '@/components/auth-layout'
import { useConnect } from '@/components/credential-dialog'
import { Illustration } from '@/components/illustration'
import { Page } from '@/components/page'
import { Button } from '@/components/ui/button'
import { Input } from '@/components/ui/input'
import { ToggleGroup, ToggleGroupItem } from '@/components/ui/toggle-group'
import { api, ApiError } from '@/lib/api'
import { MASK } from '@/lib/credentials'
import { credentialsQuery, keys, meQuery, useCredentials, useMe } from '@/lib/queries'

export const Route = createFileRoute('/settings')({
  loader: ({ context }) =>
    Promise.all([
      context.queryClient.ensureQueryData(meQuery()),
      context.queryClient.ensureQueryData(credentialsQuery()),
      context.queryClient.ensureQueryData(emailQuery),
    ]),
  head: () => ({ meta: [{ title: 'Settings · sutra' }] }),
  component: SettingsPage,
})

const emailQuery = { queryKey: ['settings', 'email'], queryFn: api.emailSettings }

function Section(props: { title: string; description: string; children: ReactNode }) {
  return (
    <section className="grid gap-6 rounded-xl border bg-card p-6 shadow-xs lg:grid-cols-[260px_1fr]">
      <div>
        <h2 className="font-semibold">{props.title}</h2>
        <p className="mt-1 text-sm text-muted-foreground">{props.description}</p>
      </div>
      <div className="max-w-lg">{props.children}</div>
    </section>
  )
}

function SettingsPage() {
  const { theme, setTheme } = useTheme()
  return (
    <Page title="Settings" description="Your account and this instance's preferences.">
      <div className="flex items-center gap-6 rounded-xl border bg-panel px-6 py-4">
        <Illustration svg={adjust} className="hidden w-32 shrink-0 sm:block" />
        <p className="text-sm text-muted-foreground">
          sutra has one account: the administrator. Changing the password logs out every other browser.
        </p>
      </div>
      <Section title="Account" description="The name or email you log in with, and your password.">
        <AccountForm />
      </Section>
      <Section
        title="Email"
        description="Sends password reset links. Use any SMTP server (Gmail with an app password, Outlook, Brevo, SES…) or connect Gmail with OAuth."
      >
        <EmailForm />
      </Section>
      <Section title="Appearance" description="Light matches the default design.">
        <ToggleGroup type="single" variant="outline" value={theme} onValueChange={(v) => v && setTheme(v)}>
          <ToggleGroupItem value="light" aria-label="Light">
            <Sun /> Light
          </ToggleGroupItem>
          <ToggleGroupItem value="dark" aria-label="Dark">
            <Moon /> Dark
          </ToggleGroupItem>
          <ToggleGroupItem value="system" aria-label="System">
            <Monitor /> System
          </ToggleGroupItem>
        </ToggleGroup>
      </Section>
    </Page>
  )
}

function AccountForm() {
  const qc = useQueryClient()
  const { data: me } = useMe()
  const [username, setUsername] = useState(me?.name ?? '')
  const [email, setEmail] = useState(me?.email ?? '')
  const [newPassword, setNewPassword] = useState('')
  const [currentPassword, setCurrent] = useState('')
  const [busy, setBusy] = useState(false)
  const [error, setError] = useState('')

  const submit = async (e: FormEvent) => {
    e.preventDefault()
    setBusy(true)
    setError('')
    try {
      await api.updateMe({ username, email, currentPassword, newPassword })
      await qc.invalidateQueries({ queryKey: meQuery().queryKey })
      setCurrent('')
      setNewPassword('')
      toast.success(newPassword ? 'Saved. Other browsers are logged out.' : 'Account saved')
    } catch (err) {
      setError(
        err instanceof ApiError && err.status === 429
          ? 'Too many wrong passwords. Wait a minute and try again.'
          : err instanceof Error
            ? err.message
            : String(err),
      )
    } finally {
      setBusy(false)
    }
  }

  return (
    <form onSubmit={(e) => void submit(e)} className="space-y-4">
      <div className="grid gap-4 sm:grid-cols-2">
        <Field id="account-username" label="Username">
          <Input
            id="account-username"
            value={username}
            onChange={(e) => setUsername(e.target.value)}
            required
          />
        </Field>
        <Field id="account-email" label="Email">
          <Input
            id="account-email"
            type="email"
            value={email}
            onChange={(e) => setEmail(e.target.value)}
            required
          />
        </Field>
      </div>
      <Field
        id="account-new"
        label="New password"
        hint="Leave empty to keep the current one. At least 8 characters."
      >
        <PasswordInput
          id="account-new"
          value={newPassword}
          minLength={8}
          autoComplete="new-password"
          onChange={(e) => setNewPassword(e.target.value)}
          className="h-9 text-sm md:text-sm"
        />
      </Field>
      <Field id="account-current" label="Current password" hint="Needed to save any change.">
        <PasswordInput
          id="account-current"
          value={currentPassword}
          required
          autoComplete="current-password"
          onChange={(e) => setCurrent(e.target.value)}
          className="h-9 text-sm md:text-sm"
        />
      </Field>
      {error && (
        <p
          role="alert"
          className="rounded-lg border border-destructive/30 bg-destructive/5 px-3 py-2 text-sm text-destructive"
        >
          {error}
        </p>
      )}
      <Button type="submit" disabled={busy}>
        {busy ? 'Saving…' : 'Save account'}
      </Button>
    </form>
  )
}

const GMAIL = {
  authUrl: 'https://accounts.google.com/o/oauth2/v2/auth?access_type=offline&prompt=consent',
  tokenUrl: 'https://oauth2.googleapis.com/token',
  scope: 'https://www.googleapis.com/auth/gmail.send',
}
const selectCls = 'h-9 w-full rounded-lg border border-input bg-transparent px-2 text-sm dark:bg-input/30'

function EmailForm() {
  const qc = useQueryClient()
  const { data: cfg } = useQuery(emailQuery)
  const { data: creds = [] } = useCredentials()
  const connect = useConnect()
  const current = creds.find((c) => c.id === cfg?.credentialId)
  const [kind, setKind] = useState<'smtp' | 'oauth2'>(current?.type === 'oauth2' ? 'oauth2' : 'smtp')
  const same = current?.type === kind ? current : undefined
  const [f, setF] = useState<Record<string, string>>({
    security: 'starttls',
    port: '587',
    ...Object.fromEntries(Object.entries(same?.data ?? {}).filter(([, v]) => v !== MASK)),
    from: cfg?.from ?? '',
  })
  const [secret, setSecret] = useState('')
  const [busy, setBusy] = useState(false)
  const set = (k: string) => (e: { target: { value: string } }) => setF({ ...f, [k]: e.target.value })
  const refresh = () =>
    Promise.all([
      qc.invalidateQueries({ queryKey: emailQuery.queryKey }),
      qc.invalidateQueries({ queryKey: keys.credentials }),
    ])

  const save = async (e: FormEvent) => {
    e.preventDefault()
    setBusy(true)
    try {
      const data: Record<string, string> =
        kind === 'smtp'
          ? { host: f.host ?? '', port: f.port ?? '', security: f.security ?? 'starttls', user: f.user ?? '' }
          : { ...GMAIL, clientId: f.clientId ?? '', grantType: 'authorization_code' }
      const key = kind === 'smtp' ? 'password' : 'clientSecret'
      const body = { data: secret ? { ...data, [key]: secret } : data }
      const c = same
        ? await api.updateCredential(same.id, { name: same.name, ...body })
        : await api.createCredential({
            name: kind === 'smtp' ? 'Email (SMTP)' : 'Email (Gmail)',
            type: kind,
            ...body,
          })
      await api.putEmailSettings({ credentialId: c.id, from: f.from ?? '', baseUrl: location.origin })
      setSecret('')
      await refresh()
      toast.success(kind === 'oauth2' && !same ? 'Saved. Now connect Gmail.' : 'Email settings saved')
    } catch (err) {
      toast.error('Could not save', { description: err instanceof Error ? err.message : String(err) })
    } finally {
      setBusy(false)
    }
  }

  const test = async () => {
    setBusy(true)
    try {
      const r = await api.testEmail()
      if (r.ok) toast.success('Test email sent', { description: r.message })
      else toast.error('Test email failed', { description: r.message })
    } finally {
      setBusy(false)
    }
  }

  const off = async () => {
    await api.putEmailSettings({ credentialId: '', from: '', baseUrl: '' })
    await refresh()
    toast.success('Email turned off')
  }

  return (
    <form onSubmit={(e) => void save(e)} className="space-y-4">
      <ToggleGroup
        type="single"
        variant="outline"
        value={kind}
        onValueChange={(v) => v && setKind(v as 'smtp' | 'oauth2')}
      >
        <ToggleGroupItem value="smtp">
          <Mail /> SMTP
        </ToggleGroupItem>
        <ToggleGroupItem value="oauth2">
          <Link2 /> Gmail (OAuth)
        </ToggleGroupItem>
      </ToggleGroup>
      {kind === 'smtp' ? (
        <>
          <p className="text-xs text-muted-foreground">
            Gmail: host <code>smtp.gmail.com</code>, port 587, STARTTLS, your address as username and an{' '}
            <a className="text-brand underline" href="https://myaccount.google.com/apppasswords">
              app password
            </a>{' '}
            (needs 2-Step Verification).
          </p>
          <div className="grid gap-4 sm:grid-cols-[1fr_90px_130px]">
            <Field id="smtp-host" label="Host">
              <Input
                id="smtp-host"
                value={f.host ?? ''}
                onChange={set('host')}
                placeholder="smtp.example.com"
                required
              />
            </Field>
            <Field id="smtp-port" label="Port">
              <Input id="smtp-port" value={f.port ?? ''} onChange={set('port')} inputMode="numeric" />
            </Field>
            <Field id="smtp-security" label="Security">
              <select id="smtp-security" className={selectCls} value={f.security} onChange={set('security')}>
                <option value="starttls">STARTTLS</option>
                <option value="tls">TLS</option>
                <option value="none">None</option>
              </select>
            </Field>
          </div>
          <div className="grid gap-4 sm:grid-cols-2">
            <Field id="smtp-user" label="Username">
              <Input id="smtp-user" value={f.user ?? ''} onChange={set('user')} autoComplete="off" />
            </Field>
            <Field id="smtp-password" label="Password">
              <PasswordInput
                id="smtp-password"
                value={secret}
                onChange={(e) => setSecret(e.target.value)}
                placeholder={same ? 'Set (leave blank to keep)' : undefined}
                autoComplete="new-password"
                className="h-9 text-sm md:text-sm"
              />
            </Field>
          </div>
        </>
      ) : (
        <>
          <p className="text-xs text-muted-foreground">
            In Google Cloud Console, create an OAuth client (Web application), enable the Gmail API and add{' '}
            <code>{location.origin}/oauth2/callback</code> as a redirect URI. sutra asks only to send mail (
            <code>gmail.send</code>) and stores a token, not your password.
          </p>
          <div className="grid gap-4 sm:grid-cols-2">
            <Field id="gmail-client" label="Client ID">
              <Input id="gmail-client" value={f.clientId ?? ''} onChange={set('clientId')} required />
            </Field>
            <Field id="gmail-secret" label="Client secret">
              <PasswordInput
                id="gmail-secret"
                value={secret}
                onChange={(e) => setSecret(e.target.value)}
                placeholder={same ? 'Set (leave blank to keep)' : undefined}
                autoComplete="new-password"
                className="h-9 text-sm md:text-sm"
              />
            </Field>
          </div>
        </>
      )}
      <Field
        id="email-from"
        label="From address"
        hint={kind === 'oauth2' ? 'Your Gmail address.' : undefined}
      >
        <Input id="email-from" type="email" value={f.from ?? ''} onChange={set('from')} required />
      </Field>
      <div className="flex flex-wrap items-center gap-2">
        <Button type="submit" disabled={busy}>
          Save email
        </Button>
        {same && kind === 'oauth2' && (
          <Button type="button" variant="outline" onClick={() => void connect(same.id)}>
            <Link2 /> {same.data.accessToken === MASK ? 'Reconnect Gmail' : 'Connect Gmail'}
          </Button>
        )}
        {same && (
          <Button type="button" variant="outline" disabled={busy} onClick={() => void test()}>
            <Send /> Send test email
          </Button>
        )}
        {cfg?.credentialId && (
          <Button type="button" variant="ghost" onClick={() => void off()}>
            Turn off
          </Button>
        )}
      </div>
      {cfg?.credentialId && (
        <p className="text-xs text-muted-foreground">
          Reset links point to <code>{cfg.baseUrl}</code> (this page's address when you saved).
        </p>
      )}
    </form>
  )
}
