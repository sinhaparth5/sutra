import { useQueryClient } from '@tanstack/react-query'
import { createFileRoute } from '@tanstack/react-router'
import { Monitor, Moon, Sun } from 'lucide-react'
import { useTheme } from 'next-themes'
import { useState, type FormEvent, type ReactNode } from 'react'
import { toast } from 'sonner'

import adjust from '@/assets/illustrations/adjust-settings.svg?raw'
import { Field, PasswordInput } from '@/components/auth-layout'
import { Illustration } from '@/components/illustration'
import { Page } from '@/components/page'
import { Button } from '@/components/ui/button'
import { Input } from '@/components/ui/input'
import { ToggleGroup, ToggleGroupItem } from '@/components/ui/toggle-group'
import { api, ApiError } from '@/lib/api'
import { meQuery, useMe } from '@/lib/queries'

export const Route = createFileRoute('/settings')({
  loader: ({ context }) => context.queryClient.ensureQueryData(meQuery()),
  head: () => ({ meta: [{ title: 'Settings · sutra' }] }),
  component: SettingsPage,
})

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
