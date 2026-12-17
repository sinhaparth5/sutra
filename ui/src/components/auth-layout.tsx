import { Eye, EyeOff } from 'lucide-react'
import { useState } from 'react'

import { Illustration } from '@/components/illustration'
import { Input } from '@/components/ui/input'
import { cn } from '@/lib/utils'

// The login and setup pages (designed in Figma for #70): brand panel left, form right.
export function AuthLayout(props: {
  art: string
  headline: string
  sub: string
  chips: string[]
  children: React.ReactNode
}) {
  return (
    <main className="grid min-h-svh bg-background lg:grid-cols-[minmax(0,660px)_1fr]">
      <aside className="relative hidden flex-col justify-between overflow-hidden bg-panel p-12 lg:flex">
        <div aria-hidden className="absolute -top-24 -right-16 size-[520px] rounded-full bg-brand-soft/90" />
        <div
          aria-hidden
          className="absolute -bottom-20 -left-36 size-[440px] rounded-full bg-brand-soft/70"
        />
        <div aria-hidden className="absolute -right-10 -bottom-24 size-60 rounded-full bg-brand-soft/50" />
        <Logo className="relative" />
        <Illustration svg={props.art} className="relative mx-auto w-full max-w-[480px]" />
        <div className="relative space-y-3.5">
          <h2 className="max-w-[520px] text-[34px] leading-[1.15] font-semibold tracking-tight whitespace-pre-line">
            {props.headline}
          </h2>
          <p className="max-w-[480px] text-muted-foreground">{props.sub}</p>
          <ul className="flex flex-wrap gap-2 pt-2.5">
            {props.chips.map((c) => (
              <li
                key={c}
                className="flex items-center gap-1.5 rounded-full border bg-card px-3 py-1.5 text-[13px] font-medium"
              >
                <span className="size-1.5 rounded-full bg-brand" />
                {c}
              </li>
            ))}
          </ul>
        </div>
      </aside>
      <section className="flex flex-col items-center justify-center p-6">
        <Logo className="mb-10 lg:hidden" />
        <div className="w-full max-w-[400px]">{props.children}</div>
      </section>
    </main>
  )
}

export function Logo({ className }: { className?: string }) {
  return (
    <div className={cn('flex items-center gap-2.5', className)}>
      <img src="/favicon.svg" alt="" className="size-8" />
      <span className="text-xl font-semibold tracking-tight">sutra</span>
    </div>
  )
}

// The label holds only its text (the action link sits beside it), so the input's accessible name
// is exactly `label`.
export function Field(props: {
  id: string
  label: string
  hint?: React.ReactNode
  action?: React.ReactNode
  children: React.ReactNode
}) {
  return (
    <div className="space-y-2">
      <div className="flex items-center justify-between text-sm font-medium">
        <label htmlFor={props.id}>{props.label}</label>
        {props.action}
      </div>
      {props.children}
      {props.hint && <p className="text-[12.5px] text-muted-foreground">{props.hint}</p>}
    </div>
  )
}

export const authInput = 'h-11 rounded-[10px] bg-card px-3.5 text-[15px] md:text-[15px]'

export function PasswordInput(props: React.ComponentProps<typeof Input>) {
  const [shown, setShown] = useState(false)
  return (
    <div className="relative">
      <Input
        {...props}
        type={shown ? 'text' : 'password'}
        className={cn(authInput, 'pr-11', props.className)}
      />
      <button
        type="button"
        onClick={() => setShown(!shown)}
        aria-label={shown ? 'Hide password' : 'Show password'}
        className="absolute top-1/2 right-2 grid size-8 -translate-y-1/2 place-items-center rounded-md text-muted-foreground outline-none hover:text-foreground focus-visible:ring-2 focus-visible:ring-ring"
      >
        {shown ? <EyeOff className="size-[18px]" /> : <Eye className="size-[18px]" />}
      </button>
    </div>
  )
}
