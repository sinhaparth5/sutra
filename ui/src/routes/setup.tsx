import { createFileRoute, redirect } from '@tanstack/react-router'
import { ArrowRight, Lock } from 'lucide-react'
import { useState } from 'react'

import art from '@/assets/illustrations/iso-workflow.svg?raw'
import { AuthLayout, Field, PasswordInput, authInput } from '@/components/auth-layout'
import { Button } from '@/components/ui/button'
import { Input } from '@/components/ui/input'
import { ApiError, api } from '@/lib/api'
import { strength } from '@/lib/password'
import { cn } from '@/lib/utils'

export const Route = createFileRoute('/setup')({
  head: () => ({ meta: [{ title: 'Set up · sutra' }] }),
  beforeLoad: async () => {
    if (!(await api.authStatus()).setupRequired) throw redirect({ to: '/login', search: { next: undefined } })
  },
  component: SetupPage,
})

const levels = ['Too short', 'Weak', 'Fair', 'Good', 'Strong'] as const

function SetupPage() {
  const [f, setF] = useState({ username: '', email: '', password: '', confirm: '', code: '' })
  const [error, setError] = useState('')
  const [busy, setBusy] = useState(false)
  const set = (k: keyof typeof f) => (e: React.ChangeEvent<HTMLInputElement>) =>
    setF({ ...f, [k]: e.target.value })
  const score = strength(f.password)
  const mismatch = f.confirm !== '' && f.confirm !== f.password

  const submit = async (e: React.FormEvent) => {
    e.preventDefault()
    if (mismatch) return
    setBusy(true)
    setError('')
    try {
      await api.setup({
        username: f.username.trim(),
        email: f.email.trim(),
        password: f.password,
        code: f.code,
      })
      location.assign('/')
    } catch (err) {
      setError(err instanceof ApiError ? err.message : 'Setup failed')
      setBusy(false)
    }
  }

  return (
    <AuthLayout
      art={art}
      headline={'Let’s set up your\nworkspace.'}
      sub="One admin account guards the editor, the API and every credential in the vault. It only takes a minute."
      chips={['Step 1 of 2', 'Account', 'Then: email (optional)']}
    >
      <form onSubmit={submit} className="space-y-[18px]">
        <div className="space-y-2 pb-2">
          <p className="text-[12.5px] font-medium tracking-wide text-muted-foreground">FIRST RUN</p>
          <h1 className="text-3xl font-semibold tracking-tight">Create your admin account</h1>
          <p className="text-[15px] text-muted-foreground">
            This is the first and only account on this sutra instance.
          </p>
        </div>
        <div className="grid grid-cols-2 gap-3">
          <Field id="username" label="Username">
            <Input
              id="username"
              className={authInput}
              autoComplete="username"
              placeholder="admin"
              pattern="[A-Za-z0-9._\-]{1,64}"
              title="Letters, digits, '.', '_' or '-'"
              required
              autoFocus
              value={f.username}
              onChange={set('username')}
            />
          </Field>
          <Field id="email" label="Email">
            <Input
              id="email"
              className={authInput}
              type="email"
              autoComplete="email"
              placeholder="you@example.com"
              required
              value={f.email}
              onChange={set('email')}
            />
          </Field>
        </div>
        <div className="space-y-2">
          <Field id="password" label="Password">
            <PasswordInput
              id="password"
              autoComplete="new-password"
              minLength={8}
              required
              value={f.password}
              onChange={set('password')}
            />
          </Field>
          <div className="flex gap-1.5" aria-hidden>
            {[1, 2, 3, 4].map((i) => (
              <span
                key={i}
                className={cn('h-1 flex-1 rounded-full', i <= score ? 'bg-brand' : 'bg-border')}
              />
            ))}
          </div>
          <p className="text-[12.5px] text-muted-foreground" aria-live="polite">
            {f.password ? levels[score] : 'At least 8 characters; 12 or more is better'}
          </p>
        </div>
        <Field
          id="confirm"
          label="Confirm password"
          hint={mismatch ? <span className="text-destructive">The passwords do not match</span> : undefined}
        >
          <PasswordInput
            id="confirm"
            autoComplete="new-password"
            required
            aria-invalid={mismatch}
            value={f.confirm}
            onChange={set('confirm')}
          />
        </Field>
        <Field
          id="code"
          label="Setup code"
          hint="Printed in the server log on first start. Proves you own this machine."
        >
          <Input
            id="code"
            className={cn(authInput, 'font-mono tracking-[0.08em] uppercase')}
            placeholder="XXXX-XXXX"
            autoComplete="one-time-code"
            required
            value={f.code}
            onChange={set('code')}
          />
        </Field>
        {error && (
          <p role="alert" className="rounded-lg bg-destructive/10 px-3 py-2 text-sm text-destructive">
            {error}
          </p>
        )}
        <Button
          type="submit"
          className="h-11 w-full rounded-[10px] text-[15px]"
          disabled={busy || mismatch || score === 0}
        >
          Create account <ArrowRight />
        </Button>
        <p className="flex items-center justify-center gap-2 text-[12.5px] text-muted-foreground">
          <Lock className="size-3.5" /> Add password reset by email later in Settings
        </p>
      </form>
    </AuthLayout>
  )
}
