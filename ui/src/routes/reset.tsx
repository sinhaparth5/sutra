import { createFileRoute } from '@tanstack/react-router'
import { ArrowRight } from 'lucide-react'
import { useState } from 'react'

import art from '@/assets/illustrations/enter-password.svg?raw'
import { AuthLayout, Field, PasswordInput } from '@/components/auth-layout'
import { Button } from '@/components/ui/button'
import { ApiError, api } from '@/lib/api'

export const Route = createFileRoute('/reset')({
  head: () => ({ meta: [{ title: 'Reset password · sutra' }] }),
  validateSearch: (s: Record<string, unknown>) => ({ token: typeof s.token === 'string' ? s.token : '' }),
  component: ResetPage,
})

function ResetPage() {
  const { token } = Route.useSearch()
  const [password, setPassword] = useState('')
  const [confirm, setConfirm] = useState('')
  const [error, setError] = useState('')
  const [busy, setBusy] = useState(false)
  const mismatch = confirm !== '' && confirm !== password

  const submit = async (e: React.FormEvent) => {
    e.preventDefault()
    setBusy(true)
    setError('')
    try {
      await api.resetPassword(token, password)
      location.assign('/') // a full load: the telemetry socket reconnects with the new cookie
    } catch (err) {
      setError(
        err instanceof ApiError && err.code === 'rate_limited'
          ? 'Too many attempts. Wait a minute, then try again.'
          : err instanceof Error
            ? err.message
            : 'Reset failed',
      )
      setBusy(false)
    }
  }

  return (
    <AuthLayout
      art={art}
      headline={'Choose a new password.'}
      sub="Every browser that is logged in now will be logged out. You stay logged in here."
      chips={['argon2id', 'Single-use link']}
    >
      <form onSubmit={submit} className="space-y-5">
        <div className="space-y-2 pb-2">
          <h1 className="text-3xl font-semibold tracking-tight">Reset password</h1>
          <p className="text-[15px] text-muted-foreground">At least 8 characters.</p>
        </div>
        <Field id="password" label="New password">
          <PasswordInput
            id="password"
            autoComplete="new-password"
            autoFocus
            minLength={8}
            required
            value={password}
            onChange={(e) => setPassword(e.target.value)}
          />
        </Field>
        <Field id="confirm" label="Confirm password">
          <PasswordInput
            id="confirm"
            autoComplete="new-password"
            required
            value={confirm}
            onChange={(e) => setConfirm(e.target.value)}
          />
        </Field>
        {mismatch && <p className="text-sm text-destructive">The passwords do not match.</p>}
        {!token && <p className="text-sm text-destructive">This link has no token. Ask for a new one.</p>}
        {error && (
          <p role="alert" className="rounded-lg bg-destructive/10 px-3 py-2 text-sm text-destructive">
            {error}{' '}
            <a href="/forgot" className="font-medium underline">
              Ask for a new link
            </a>
          </p>
        )}
        <Button
          type="submit"
          className="h-11 w-full rounded-[10px] text-[15px]"
          disabled={busy || !token || password.length < 8 || password !== confirm}
        >
          Set password <ArrowRight />
        </Button>
      </form>
    </AuthLayout>
  )
}
