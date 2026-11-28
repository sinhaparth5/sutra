import type { ReactNode } from 'react'

export function Page({
  title,
  description,
  children,
}: {
  title: string
  description?: string
  children?: ReactNode
}) {
  return (
    <div className="flex flex-col gap-6 p-6">
      <div>
        <h1 className="text-2xl font-semibold tracking-tight">{title}</h1>
        {description && <p className="mt-1 text-sm text-muted-foreground">{description}</p>}
      </div>
      {children ?? (
        <div className="grid h-64 place-items-center rounded-xl border border-dashed bg-muted/40">
          <span className="label-mono">Coming in a later phase</span>
        </div>
      )}
    </div>
  )
}
