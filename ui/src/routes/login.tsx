import { createFileRoute, redirect } from '@tanstack/react-router'
import { ArrowRight, Lock } from 'lucide-react'
import { useState } from 'react'

import art from '@/assets/illustrations/secure-login.svg?raw'
import { AuthLayout, Field, PasswordInput, authInput } from '@/components/auth-layout'
import { Button } from '@/components/ui/button'
import { Input } from '@/components/ui/input'
import { ApiError, api } from '@/lib/api'

export const Route = createFileRoute('/login')({
  head: () => ({ meta: [{ title: 'Log in · sutra' }] }),
  validateSearch: (s: Record<string, unknown>) => ({ next: typeof s.next === 'string' ? s.next : undefined }),
  beforeLoad: async () => {
    const s = await api.authStatus()
    if (s.setupRequired) throw redirect({ to: '/setup' })
    return { emailReset: s.emailReset }
  },
  component: LoginPage,
})

function LoginPage() {
  const { next } = Route.useSearch()
  const { emailReset } = Route.useRouteContext()
  const [username, setUsername] = useState('')
  const [password, setPassword] = useState('')
  const [error, setError] = useState('')
  const [busy, setBusy] = useState(false)

  const submit = async (e: React.FormEvent) => {
    e.preventDefault()
    setBusy(true)
    setError('')
    try {
      await api.login(username.trim(), password)
      // A full load, so the telemetry socket reconnects with the new cookie. Same-origin paths only.
      location.assign(next?.startsWith('/') && !next.startsWith('//') ? next : '/')
    } catch (err) {
      setError(
        err instanceof ApiError && err.code === 'rate_limited'
          ? 'Too many attempts. Wait a minute, then try again.'
          : err instanceof ApiError
            ? err.message
            : 'Login failed',
      )
      setBusy(false)
    }
  }

  return (
    <AuthLayout
      art={art}
      headline={'Automate the boring parts.\nKeep every byte at home.'}
      sub="sutra runs your workflows from a single binary on your own machine — no cloud account, no data leaving your network."
      chips={['Single binary', 'Encrypted vault', 'Self-hosted']}
    >
      <form onSubmit={submit} className="space-y-5">
        <div className="space-y-2 pb-2">
          <h1 className="text-3xl font-semibold tracking-tight">Welcome back</h1>
          <p className="text-[15px] text-muted-foreground">Log in to your sutra workspace.</p>
        </div>
        <Field id="username" label="Username or email">
          <Input
            id="username"
            className={authInput}
            autoComplete="username"
            placeholder="you@example.com"
            autoFocus
            value={username}
            onChange={(e) => setUsername(e.target.value)}
          />
        </Field>
        <Field
          id="password"
          label="Password"
          action={
            // No email sender: the docs explain `sutra user reset-password`.
            <a
              href={
                emailReset
                  ? '/forgot'
                  : 'https://github.com/sinhaparth5/sutra/blob/master/docs/security.md#login'
              }
              className="text-[13px] font-medium text-foreground underline decoration-brand decoration-2 underline-offset-4 hover:decoration-foreground"
            >
              Forgot password?
            </a>
          }
        >
          <PasswordInput
            id="password"
            autoComplete="current-password"
            value={password}
            onChange={(e) => setPassword(e.target.value)}
          />
        </Field>
        {error && (
          <p role="alert" className="rounded-lg bg-destructive/10 px-3 py-2 text-sm text-destructive">
            {error}
          </p>
        )}
        <Button type="submit" className="h-11 w-full rounded-[10px] text-[15px]" disabled={busy || !password}>
          Log in <ArrowRight />
        </Button>
        <p className="flex items-center justify-center gap-2 text-[12.5px] text-muted-foreground">
          <Lock className="size-3.5" /> Passwords are hashed with argon2id · sessions last 7 days
        </p>
      </form>
    </AuthLayout>
  )
}
