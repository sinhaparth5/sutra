import { createFileRoute } from '@tanstack/react-router'
import { useState } from 'react'

import { Button } from '@/components/ui/button'
import { Input } from '@/components/ui/input'
import { ApiError, api } from '@/lib/api'

export const Route = createFileRoute('/login')({
  head: () => ({ meta: [{ title: 'Log in · sutra' }] }),
  validateSearch: (s: Record<string, unknown>) => ({ next: typeof s.next === 'string' ? s.next : undefined }),
  component: LoginPage,
})

function LoginPage() {
  const { next } = Route.useSearch()
  const [password, setPassword] = useState('')
  const [error, setError] = useState('')
  const [busy, setBusy] = useState(false)

  const submit = async (e: React.FormEvent) => {
    e.preventDefault()
    setBusy(true)
    setError('')
    try {
      await api.login(password)
      // A full load, so the telemetry socket reconnects with the new cookie. Same-origin paths only.
      location.assign(next?.startsWith('/') && !next.startsWith('//') ? next : '/')
    } catch (err) {
      setError(err instanceof ApiError ? err.message : 'login failed')
      setBusy(false)
    }
  }

  return (
    <main className="flex min-h-svh items-center justify-center bg-muted/40 p-4">
      <form onSubmit={submit} className="w-full max-w-sm space-y-4 rounded-xl border bg-card p-6 shadow-xs">
        <div>
          <h1 className="text-lg font-semibold">sutra</h1>
          <p className="text-sm text-muted-foreground">Enter the admin password.</p>
        </div>
        <Input
          type="password"
          autoComplete="current-password"
          aria-label="Password"
          placeholder="Password"
          autoFocus
          value={password}
          onChange={(e) => setPassword(e.target.value)}
        />
        {error && (
          <p role="alert" className="text-sm text-destructive">
            {error}
          </p>
        )}
        <Button type="submit" className="w-full" disabled={busy || !password}>
          Log in
        </Button>
      </form>
    </main>
  )
}
