import { createFileRoute } from '@tanstack/react-router'
import { ArrowLeft, Send } from 'lucide-react'
import { useState } from 'react'

import art from '@/assets/illustrations/forgot-password.svg?raw'
import sent from '@/assets/illustrations/mail-sent.svg?raw'
import { AuthLayout, Field, authInput } from '@/components/auth-layout'
import { Illustration } from '@/components/illustration'
import { Button } from '@/components/ui/button'
import { Input } from '@/components/ui/input'
import { ApiError, api } from '@/lib/api'

export const Route = createFileRoute('/forgot')({
  head: () => ({ meta: [{ title: 'Forgot password · sutra' }] }),
  component: ForgotPage,
})

function ForgotPage() {
  const [email, setEmail] = useState('')
  const [done, setDone] = useState(false)
  const [error, setError] = useState('')
  const [busy, setBusy] = useState(false)

  const submit = async (e: React.FormEvent) => {
    e.preventDefault()
    setBusy(true)
    setError('')
    try {
      await api.forgotPassword(email.trim())
      setDone(true)
    } catch (err) {
      setError(
        err instanceof ApiError && err.code === 'rate_limited'
          ? 'Too many requests. Wait a minute, then try again.'
          : err instanceof ApiError && err.status === 503
            ? 'Email is not set up on this instance. Run `sutra user reset-password` on the server instead.'
            : err instanceof Error
              ? err.message
              : 'Request failed',
      )
    } finally {
      setBusy(false)
    }
  }

  return (
    <AuthLayout
      art={art}
      headline={'Locked out?\nWe will email you a link.'}
      sub="The link works once and expires after 30 minutes. Setting a new password logs out every browser."
      chips={['Single use', '30 minutes', 'Hashed at rest']}
    >
      {done ? (
        <div className="space-y-5 text-center">
          <Illustration svg={sent} className="mx-auto w-48" />
          <h1 className="text-3xl font-semibold tracking-tight">Check your inbox</h1>
          <p className="text-[15px] text-muted-foreground">
            If <strong>{email}</strong> is the account's address, a reset link is on its way.
          </p>
          <a
            href="/login"
            className="inline-flex items-center gap-1 text-sm font-medium text-foreground underline decoration-brand decoration-2 underline-offset-4 hover:decoration-foreground"
          >
            <ArrowLeft className="size-4" /> Back to log in
          </a>
        </div>
      ) : (
        <form onSubmit={submit} className="space-y-5">
          <div className="space-y-2 pb-2">
            <h1 className="text-3xl font-semibold tracking-tight">Forgot your password?</h1>
            <p className="text-[15px] text-muted-foreground">Enter the account's email address.</p>
          </div>
          <Field id="email" label="Email">
            <Input
              id="email"
              type="email"
              className={authInput}
              autoComplete="email"
              placeholder="you@example.com"
              autoFocus
              required
              value={email}
              onChange={(e) => setEmail(e.target.value)}
            />
          </Field>
          {error && (
            <p role="alert" className="rounded-lg bg-destructive/10 px-3 py-2 text-sm text-destructive">
              {error}
            </p>
          )}
          <Button type="submit" className="h-11 w-full rounded-[10px] text-[15px]" disabled={busy || !email}>
            Send reset link <Send />
          </Button>
          <p className="text-center">
            <a
              href="/login"
              className="inline-flex items-center gap-1 text-sm font-medium text-foreground underline decoration-brand decoration-2 underline-offset-4 hover:decoration-foreground"
            >
              <ArrowLeft className="size-4" /> Back to log in
            </a>
          </p>
        </form>
      )}
    </AuthLayout>
  )
}
