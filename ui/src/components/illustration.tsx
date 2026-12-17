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
