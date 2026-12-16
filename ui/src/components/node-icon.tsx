import { svgSrc } from '@/lib/credentials'
import { nodeIcon } from '@/lib/node-icons'
import { cn } from '@/lib/utils'

// A manifest's brand logo (inline SVG, shown via <img> so it can't run script), else the built-in
// lucide icon. Dark mode gets a white chip: black logos (GitHub, OpenAI) vanish on dark tiles.
export function NodeIcon({ type, icon, className }: { type: string; icon?: string; className?: string }) {
  if (icon?.startsWith('<svg'))
    return (
      <img
        src={svgSrc(icon)}
        alt=""
        className={cn('object-contain dark:rounded-sm dark:bg-white dark:p-px', className)}
      />
    )
  const Icon = nodeIcon(type)
  return <Icon className={className} />
}
