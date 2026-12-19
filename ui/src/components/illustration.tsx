import type { ReactNode } from 'react'

import { cn } from '@/lib/utils'

// One of src/assets/illustrations/*.svg, imported with ?raw. Inlined rather than <img> so the
// accent (currentColor) follows the theme: text-brand by default.
// ponytail: the artwork's own greys stay as drawn; tune per theme if dark mode needs it.
export function Illustration({ svg, className }: { svg: string; className?: string }) {
  return (
    <div
      aria-hidden
      className={cn('text-brand [&>svg]:h-auto [&>svg]:w-full', className)}
      // Our own build-time assets, never user content.
      // oxlint-disable-next-line react/no-danger
      dangerouslySetInnerHTML={{ __html: svg }}
    />
  )
}

// A list page with nothing in it yet: artwork, one line on what goes here, and the way to add it.
export function EmptyState(props: {
  svg: string
  title: string
  children?: ReactNode
  action?: ReactNode
  className?: string
}) {
  return (
    <div
      className={cn(
        'flex flex-col items-center gap-4 rounded-3xl border border-dashed bg-card/60 px-6 py-12 text-center whitespace-normal',
        props.className,
      )}
    >
      <Illustration svg={props.svg} className="w-48 max-w-full" />
      <div className="space-y-1">
        <h2 className="text-base font-semibold">{props.title}</h2>
        {props.children && <p className="max-w-md text-sm text-muted-foreground">{props.children}</p>}
      </div>
      {props.action && <div className="flex flex-wrap justify-center gap-2">{props.action}</div>}
    </div>
  )
}
