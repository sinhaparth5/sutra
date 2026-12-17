import { useQuery, useQueryClient } from '@tanstack/react-query'
import { createFileRoute } from '@tanstack/react-router'
import { Copy, ExternalLink, Link2, Mail, Monitor, Moon, Send, Sun } from 'lucide-react'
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
import { GOOGLE_SCOPES, MASK } from '@/lib/credentials'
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
        title="Google"
        description="One OAuth client for this instance. After that, every Google credential is a Connect with Google button."
      >
        <GoogleForm />
      </Section>
      <Section
        title="Email"
        description="Sends password reset links. Use any SMTP server (Gmail with an app password, Outlook, Brevo, SES…) or a connected Google account."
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

const CONSOLE = 'https://console.cloud.google.com'
const STEPS: [string, string][] = [
  ['Create a project', `${CONSOLE}/projectcreate`],
  ['Enable the Gmail API', `${CONSOLE}/apis/library/gmail.googleapis.com`],
  ['Enable the Sheets API', `${CONSOLE}/apis/library/sheets.googleapis.com`],
  ['Enable the Drive API', `${CONSOLE}/apis/library/drive.googleapis.com`],
  ['Enable the Calendar API', `${CONSOLE}/apis/library/calendar-json.googleapis.com`],
  ['Set up the consent screen (External, add yourself as a test user)', `${CONSOLE}/auth/overview`],
  [
    'Create an OAuth client: type Web application, with the redirect URI below',
    `${CONSOLE}/auth/clients/create`,
  ],
]

/** The instance's Google OAuth client: one googleApp credential. */
function GoogleForm() {
  const { data: creds = [] } = useCredentials()
  const qc = useQueryClient()
  const app = creds.find((c) => c.type === 'googleApp')
  const [clientId, setClientId] = useState(app?.data.clientId ?? '')
  const [secret, setSecret] = useState('')
  const [busy, setBusy] = useState(false)
  const redirect = `${location.origin}/oauth2/callback`

  const save = async (e: FormEvent) => {
    e.preventDefault()
    setBusy(true)
    try {
      const data: Record<string, string> = secret ? { clientId, clientSecret: secret } : { clientId }
      if (app) await api.updateCredential(app.id, { name: app.name, data })
      else await api.createCredential({ name: 'Google app', type: 'googleApp', data })
      setSecret('')
      await qc.invalidateQueries({ queryKey: keys.credentials })
      toast.success('Google client saved. Add Google credentials from Credentials.')
    } catch (err) {
      toast.error('Could not save', { description: err instanceof Error ? err.message : String(err) })
    } finally {
      setBusy(false)
    }
  }

  return (
    <form onSubmit={(e) => void save(e)} className="space-y-4">
      <ol className="list-decimal space-y-1 pl-5 text-sm">
        {STEPS.map(([label, href]) => (
          <li key={href}>
            <a
              className="inline-flex items-center gap-1 text-brand underline"
              href={href}
              target="_blank"
              rel="noreferrer"
            >
              {label} <ExternalLink className="size-3" />
            </a>
          </li>
        ))}
      </ol>
      <Field id="google-redirect" label="Authorized redirect URI">
        <div className="flex gap-2">
          <Input id="google-redirect" readOnly value={redirect} className="font-mono text-xs" />
          <Button
            type="button"
            variant="outline"
            aria-label="Copy redirect URI"
            onClick={() => void navigator.clipboard.writeText(redirect).then(() => toast.success('Copied'))}
          >
            <Copy />
          </Button>
        </div>
      </Field>
      <div className="grid gap-4 sm:grid-cols-2">
        <Field id="google-client" label="Client ID">
          <Input id="google-client" value={clientId} onChange={(e) => setClientId(e.target.value)} required />
        </Field>
        <Field id="google-secret" label="Client secret">
          <PasswordInput
            id="google-secret"
            value={secret}
            onChange={(e) => setSecret(e.target.value)}
            placeholder={app ? 'Set (leave blank to keep)' : undefined}
            required={!app}
            autoComplete="new-password"
            className="h-9 text-sm md:text-sm"
          />
        </Field>
      </div>
      <Button type="submit" disabled={busy}>
        Save Google client
      </Button>
    </form>
  )
}

const selectCls = 'h-9 w-full rounded-lg border border-input bg-transparent px-2 text-sm dark:bg-input/30'

function EmailForm() {
  const qc = useQueryClient()
  const { data: cfg } = useQuery(emailQuery)
  const { data: creds = [] } = useCredentials()
  const connect = useConnect()
  const current = creds.find((c) => c.id === cfg?.credentialId)
  const [kind, setKind] = useState<'smtp' | 'google'>(current && current.type !== 'smtp' ? 'google' : 'smtp')
  const accounts = creds.filter((c) => c.type === 'google')
  const [account, setAccount] = useState(current?.type === 'google' ? current.id : (accounts[0]?.id ?? ''))
  const same = kind === 'smtp' && current?.type === 'smtp' ? current : undefined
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
      let id = account
      if (kind === 'smtp') {
        const data = {
          host: f.host ?? '',
          port: f.port ?? '',
          security: f.security ?? 'starttls',
          user: f.user ?? '',
        }
        const body = { data: secret ? { ...data, password: secret } : data }
        const c = same
          ? await api.updateCredential(same.id, { name: same.name, ...body })
          : await api.createCredential({ name: 'Email (SMTP)', type: 'smtp', ...body })
        id = c.id
      }
      await api.putEmailSettings({ credentialId: id, from: f.from ?? '', baseUrl: location.origin })
      setSecret('')
      await refresh()
      toast.success('Email settings saved')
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
        onValueChange={(v) => v && setKind(v as 'smtp' | 'google')}
      >
        <ToggleGroupItem value="smtp">
          <Mail /> SMTP
        </ToggleGroupItem>
        <ToggleGroupItem value="google">
          <Link2 /> Google account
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
          {current && current.type === 'oauth2' && (
            <p className="text-xs text-muted-foreground">
              Sending through the oauth2 credential <code>{current.name}</code>. Pick a Google account to
              switch.
            </p>
          )}
          <Field id="google-account" label="Account" hint="Needs the Gmail: send service.">
            <div className="flex gap-2">
              <select
                id="google-account"
                className={selectCls}
                value={account}
                onChange={(e) => setAccount(e.target.value)}
                required
              >
                {!accounts.length && <option value="">No Google accounts connected</option>}
                {accounts.map((c) => (
                  <option key={c.id} value={c.id}>
                    {c.name}
                    {c.data.email ? ` (${c.data.email})` : ''}
                  </option>
                ))}
              </select>
              <Button
                type="button"
                variant="outline"
                onClick={() => {
                  const c = api.createCredential({
                    name: 'Google (email)',
                    type: 'google',
                    data: { scope: GOOGLE_SCOPES['Gmail: send'] ?? '' },
                  })
                  void c.then((x) => setAccount(x.id))
                  void connect(c.then((x) => x.id))
                }}
              >
                <Link2 /> Connect
              </Button>
            </div>
          </Field>
        </>
      )}
      <Field
        id="email-from"
        label="From address"
        hint={kind === 'google' ? "The account's Gmail address." : undefined}
      >
        <Input id="email-from" type="email" value={f.from ?? ''} onChange={set('from')} required />
      </Field>
      <div className="flex flex-wrap items-center gap-2">
        <Button type="submit" disabled={busy}>
          Save email
        </Button>
        {cfg?.credentialId && (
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
