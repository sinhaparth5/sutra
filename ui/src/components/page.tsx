import { useRouterState } from '@tanstack/react-router'
import { Asterisk } from 'lucide-react'
import type { ReactNode } from 'react'

import { findNav } from '@/lib/nav'

export function Page({
  title,
  description,
  actions,
  children,
}: {
  title: string
  description?: string
  actions?: ReactNode
  children?: ReactNode
}) {
  const group = useRouterState({ select: (s) => findNav(s.location.pathname)?.group.label })
  return (
    <div className="flex flex-col gap-6 p-6 lg:p-8">
      <div className="flex flex-wrap items-end justify-between gap-4">
        <div className="flex items-start gap-4">
          <h1 className="title-split">
            {group && <span className="block font-light text-muted-foreground/70">{group} </span>}
            <span className="block font-semibold">{title}</span>
          </h1>
          <span
            aria-hidden
            className="mt-1 hidden size-12 place-items-center rounded-full bg-brand text-brand-foreground sm:grid"
          >
            <Asterisk className="size-6" strokeWidth={2.5} />
          </span>
        </div>
        {actions && <div className="flex flex-wrap items-center gap-2">{actions}</div>}
      </div>
      {description && <p className="-mt-3 max-w-prose text-sm text-muted-foreground">{description}</p>}
      {children ?? (
        <div className="grid h-64 place-items-center rounded-3xl border border-dashed bg-muted/40">
          <span className="label-mono">Coming in a later phase</span>
        </div>
      )}
    </div>
  )
}
