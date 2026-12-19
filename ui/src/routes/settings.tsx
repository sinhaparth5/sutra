import { useQuery, useQueryClient } from '@tanstack/react-query'
import { createFileRoute } from '@tanstack/react-router'
import { BellRing, Copy, ExternalLink, Link2, Mail, Monitor, Moon, Send, Sun, Trash2 } from 'lucide-react'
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
import { Switch } from '@/components/ui/switch'
import { ToggleGroup, ToggleGroupItem } from '@/components/ui/toggle-group'
import { api, ApiError } from '@/lib/api'
import { GOOGLE_SCOPES, MASK } from '@/lib/credentials'
import { assistantSettingsQuery, credentialsQuery, keys, meQuery, useCredentials, useMe } from '@/lib/queries'

export const Route = createFileRoute('/settings')({
  loader: ({ context }) =>
    Promise.all([
      context.queryClient.ensureQueryData(meQuery()),
      context.queryClient.ensureQueryData(credentialsQuery()),
      context.queryClient.ensureQueryData(emailQuery),
      context.queryClient.ensureQueryData(alertsQuery),
    ]),
  head: () => ({ meta: [{ title: 'Settings · sutra' }] }),
  component: SettingsPage,
})

const emailQuery = { queryKey: ['settings', 'email'], queryFn: api.emailSettings }
const alertsQuery = { queryKey: ['settings', 'alerts'], queryFn: api.alertSettings }
const mcpQuery = { queryKey: ['settings', 'mcp'], queryFn: api.mcpSettings }

function Section(props: { title: string; description: string; children: ReactNode }) {
  return (
    <section className="grid gap-6 rounded-3xl bg-card ring-1 ring-foreground/5 p-6 shadow-xs lg:grid-cols-[260px_1fr]">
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
      <div className="flex items-center gap-6 rounded-3xl bg-brand-soft px-6 py-4">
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
      <Section
        title="Alerts"
        description="Tells you when a scheduled, webhook or error workflow run fails, or a scheduled run is missed because the queue is full. Turn it off for one workflow in its settings."
      >
        <AlertsForm />
      </Section>
      <Section
        title="Assistant"
        description="The model the editor's Assistant uses to build workflows from a description. Your key stays on this server."
      >
        <AssistantForm />
      </Section>
      <Section
        title="MCP server"
        description="Lets Claude Code, Cursor and other MCP clients run workflows whose “When called by a workflow” trigger has Expose via MCP on. Each client gets its own token."
      >
        <McpForm />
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
              className="inline-flex items-center gap-1 underline decoration-brand decoration-2 underline-offset-4"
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
            <a
              className="underline decoration-brand decoration-2 underline-offset-4"
              href="https://myaccount.google.com/apppasswords"
            >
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

type Alerts = Awaited<ReturnType<typeof api.alertSettings>>

function AlertsForm() {
  const qc = useQueryClient()
  const { data: cfg } = useQuery(alertsQuery)
  const { data: email } = useQuery(emailQuery)
  const [f, setF] = useState<Alerts>(
    cfg ?? {
      enabled: false,
      email: '',
      chatType: 'slack',
      chatUrl: '',
      webhookUrl: '',
      throttleMinutes: 10,
      baseUrl: '',
    },
  )
  const [busy, setBusy] = useState(false)
  const set = (k: 'email' | 'chatUrl' | 'webhookUrl') => (e: { target: { value: string } }) =>
    setF({ ...f, [k]: e.target.value })

  const save = async (e: FormEvent) => {
    e.preventDefault()
    setBusy(true)
    try {
      setF(await api.putAlertSettings({ ...f, baseUrl: location.origin }))
      await qc.invalidateQueries({ queryKey: alertsQuery.queryKey })
      toast.success('Alert settings saved')
    } catch (err) {
      toast.error('Could not save', { description: err instanceof Error ? err.message : String(err) })
    } finally {
      setBusy(false)
    }
  }

  const test = async () => {
    setBusy(true)
    try {
      const r = await api.testAlert()
      if (r.ok) toast.success('Test alert sent', { description: r.message })
      else toast.error('Test alert failed', { description: r.message })
    } catch (err) {
      toast.error('Test alert failed', { description: err instanceof Error ? err.message : String(err) })
    } finally {
      setBusy(false)
    }
  }

  return (
    <form onSubmit={(e) => void save(e)} className="space-y-4">
      <label className="flex items-center gap-3 text-sm font-medium">
        <Switch
          aria-label="Send failure alerts"
          checked={f.enabled}
          onCheckedChange={(enabled) => setF({ ...f, enabled })}
        />
        Send failure alerts
      </label>
      <Field
        id="alert-email"
        label="Email to"
        hint={
          email?.credentialId
            ? 'Comma-separated. Sent through the email sender below.'
            : 'Set up the email sender below first.'
        }
      >
        <Input id="alert-email" value={f.email} onChange={set('email')} placeholder="you@example.com" />
      </Field>
      <div className="grid gap-4 sm:grid-cols-[130px_1fr]">
        <Field id="alert-chat-type" label="Chat">
          <select
            id="alert-chat-type"
            className={selectCls}
            value={f.chatType}
            onChange={(e) => setF({ ...f, chatType: e.target.value as Alerts['chatType'] })}
          >
            <option value="slack">Slack</option>
            <option value="teams">Teams</option>
            <option value="discord">Discord</option>
          </select>
        </Field>
        <Field id="alert-chat-url" label="Incoming webhook URL">
          <Input
            id="alert-chat-url"
            type="url"
            value={f.chatUrl}
            onChange={set('chatUrl')}
            placeholder="https://hooks.slack.com/services/…"
          />
        </Field>
      </div>
      <Field
        id="alert-webhook"
        label="Generic webhook URL"
        hint="Gets a JSON POST: {event, workflow, execution, text}."
      >
        <Input id="alert-webhook" type="url" value={f.webhookUrl} onChange={set('webhookUrl')} />
      </Field>
      <Field
        id="alert-throttle"
        label="Minutes between alerts per workflow"
        hint="Only the first failure in this window is sent. 0 sends every one."
      >
        <Input
          id="alert-throttle"
          type="number"
          min={0}
          max={1440}
          value={f.throttleMinutes}
          onChange={(e) => setF({ ...f, throttleMinutes: Number(e.target.value) })}
          className="w-28"
        />
      </Field>
      <div className="flex flex-wrap items-center gap-2">
        <Button type="submit" disabled={busy}>
          Save alerts
        </Button>
        {(cfg?.email || cfg?.chatUrl || cfg?.webhookUrl) && (
          <Button type="button" variant="outline" disabled={busy} onClick={() => void test()}>
            <BellRing /> Send test alert
          </Button>
        )}
      </div>
    </form>
  )
}

type AssistantSettings = Awaited<ReturnType<typeof api.assistantSettings>>
const MODEL_HINT: Record<string, string> = {
  anthropicApiKey: 'e.g. claude-opus-5-5',
  openaiApiKey: 'e.g. gpt-5',
  '': 'e.g. llama3.2',
}

// Not in the loader: the page still opens when this one request fails.
function AssistantForm() {
  const { data: cfg, error } = useQuery(assistantSettingsQuery())
  if (error) return <p className="text-sm text-destructive">{error.message}</p>
  return cfg ? <AssistantFields cfg={cfg} /> : null
}

function AssistantFields({ cfg }: { cfg: AssistantSettings }) {
  const qc = useQueryClient()
  const { data: creds = [] } = useCredentials()
  const keyed = creds.filter((c) => c.type === 'anthropicApiKey' || c.type === 'openaiApiKey')
  const [f, setF] = useState(cfg)
  const [busy, setBusy] = useState(false)
  const type = creds.find((c) => c.id === f.credentialId)?.type ?? ''

  const save = async (e: FormEvent) => {
    e.preventDefault()
    setBusy(true)
    try {
      setF(await api.putAssistantSettings(f))
      await qc.invalidateQueries({ queryKey: assistantSettingsQuery().queryKey })
      toast.success('Assistant settings saved')
    } catch (err) {
      toast.error('Could not save', { description: err instanceof Error ? err.message : String(err) })
    } finally {
      setBusy(false)
    }
  }

  return (
    <form onSubmit={(e) => void save(e)} className="space-y-4">
      <Field
        id="assistant-credential"
        label="Provider key"
        hint={
          keyed.length ? undefined : 'Add an Anthropic or OpenAI API key under Credentials, or use Ollama.'
        }
      >
        <select
          id="assistant-credential"
          className={selectCls}
          value={f.credentialId}
          onChange={(e) => setF({ ...f, credentialId: e.target.value })}
        >
          <option value="">Ollama (no key)</option>
          {keyed.map((c) => (
            <option key={c.id} value={c.id}>
              {c.name} ({c.type === 'anthropicApiKey' ? 'Anthropic' : 'OpenAI'})
            </option>
          ))}
        </select>
      </Field>
      <Field id="assistant-model" label="Model" hint="Empty turns the assistant off.">
        <Input
          id="assistant-model"
          value={f.model}
          onChange={(e) => setF({ ...f, model: e.target.value })}
          placeholder={MODEL_HINT[type]}
        />
      </Field>
      <Field
        id="assistant-url"
        label="Base URL"
        hint="Empty uses the provider's default (Ollama: http://localhost:11434). Set it for an OpenAI-compatible server."
      >
        <Input
          id="assistant-url"
          type="url"
          value={f.baseUrl}
          onChange={(e) => setF({ ...f, baseUrl: e.target.value })}
        />
      </Field>
      <Button type="submit" disabled={busy}>
        Save assistant
      </Button>
    </form>
  )
}

function CopyButton({ label, text }: { label: string; text: string }) {
  return (
    <Button
      type="button"
      variant="outline"
      aria-label={label}
      onClick={() => void navigator.clipboard.writeText(text).then(() => toast.success('Copied'))}
    >
      <Copy />
    </Button>
  )
}

function McpForm() {
  const qc = useQueryClient()
  const { data: cfg } = useQuery(mcpQuery)
  const [name, setName] = useState('')
  const [made, setMade] = useState<string>()
  const [busy, setBusy] = useState(false)
  const url = `${location.origin}/mcp`
  const add = `claude mcp add --transport http sutra ${url} --header "Authorization: Bearer ${made ?? '<token>'}"`

  const run = async (what: string, f: () => Promise<unknown>) => {
    setBusy(true)
    try {
      await f()
      await qc.invalidateQueries({ queryKey: mcpQuery.queryKey })
    } catch (err) {
      toast.error(`Could not ${what}`, { description: err instanceof Error ? err.message : String(err) })
    } finally {
      setBusy(false)
    }
  }
  const create = (e: FormEvent) => {
    e.preventDefault()
    void run('create the token', async () => {
      setMade((await api.createMcpToken(name.trim())).token)
      setName('')
    })
  }

  return (
    <div className="space-y-5">
      <Field id="mcp-url" label="Endpoint">
        <div className="flex gap-2">
          <Input id="mcp-url" value={url} readOnly />
          <CopyButton label="Copy endpoint" text={url} />
        </div>
      </Field>
      <label className="flex items-center justify-between gap-4 text-sm">
        <span>
          Read-only tools
          <span className="block text-muted-foreground">Also list workflows and read executions.</span>
        </span>
        <Switch
          aria-label="Read-only tools"
          checked={cfg?.readTools ?? false}
          disabled={busy || !cfg}
          onCheckedChange={(on) => void run('save', () => api.putMcpSettings(on))}
        />
      </label>
      <form onSubmit={create} className="flex items-end gap-2">
        <div className="flex-1">
          <Field id="mcp-token-name" label="New token">
            <Input
              id="mcp-token-name"
              value={name}
              maxLength={100}
              placeholder="Claude Code on my laptop"
              onChange={(e) => setName(e.target.value)}
            />
          </Field>
        </div>
        <Button type="submit" disabled={busy || !name.trim()}>
          Create token
        </Button>
      </form>
      {made && (
        <div className="space-y-2 rounded-lg border bg-muted/40 p-3 text-sm">
          <p>Copy it now: it is not shown again.</p>
          <div className="flex gap-2">
            <Input aria-label="New MCP token" value={made} readOnly className="font-mono" />
            <CopyButton label="Copy token" text={made} />
          </div>
          <p className="text-muted-foreground">Add it to Claude Code:</p>
          <div className="flex gap-2">
            <Input aria-label="Claude Code command" value={add} readOnly className="font-mono text-xs" />
            <CopyButton label="Copy command" text={add} />
          </div>
        </div>
      )}
      {cfg && cfg.tokens.length > 0 && (
        <ul aria-label="MCP tokens" className="divide-y rounded-lg border text-sm">
          {cfg.tokens.map((t) => (
            <li key={t.id} className="flex items-center justify-between gap-2 px-3 py-2">
              <span>
                {t.name}
                {t.createdAt && (
                  <span className="ml-2 text-muted-foreground">
                    {new Date(t.createdAt).toLocaleDateString()}
                  </span>
                )}
              </span>
              <Button
                variant="ghost"
                size="sm"
                aria-label={`Revoke ${t.name}`}
                disabled={busy}
                onClick={() => void run('revoke the token', () => api.deleteMcpToken(t.id))}
              >
                <Trash2 /> Revoke
              </Button>
            </li>
          ))}
        </ul>
      )}
    </div>
  )
}
