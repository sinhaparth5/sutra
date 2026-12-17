import { X } from 'lucide-react'

import { Button } from '@/components/ui/button'
import {
  Command,
  CommandEmpty,
  CommandGroup,
  CommandInput,
  CommandItem,
  CommandList,
} from '@/components/ui/command'
import type { NodeType } from '@/lib/api'
import { DRAG_TYPE, groupOf, groups, labelOf } from '@/lib/graph'
import { NodeIcon } from '@/components/node-icon'

/** Docked panel rather than a modal sheet, so items can be dragged onto the canvas behind it. */
export function NodePalette({
  types,
  onPick,
  onClose,
}: {
  types: NodeType[]
  onPick: (type: string) => void
  onClose: () => void
}) {
  return (
    <div className="w-80 overflow-hidden rounded-lg border bg-popover shadow-lg">
      <div className="flex items-center justify-between border-b px-3 py-2">
        <span className="label-mono">Add node</span>
        <Button variant="ghost" size="icon-xs" aria-label="Close" onClick={onClose}>
          <X />
        </Button>
      </div>
      <Command>
        <CommandInput placeholder="Search nodes…" autoFocus />
        <CommandList className="max-h-[min(28rem,calc(100svh-12rem))]">
          <CommandEmpty>No node matches.</CommandEmpty>
          {groups.map((g) => {
            const items = types.filter((t) => groupOf(t.type) === g)
            return (
              items.length > 0 && (
                <CommandGroup key={g} heading={g}>
                  {items.map((t) => {
                    return (
                      <CommandItem
                        key={t.type}
                        value={`${labelOf(t.type)} ${t.type}`}
                        onSelect={() => onPick(t.type)}
                        draggable
                        onDragStart={(e) => {
                          e.dataTransfer.setData(DRAG_TYPE, t.type)
                          e.dataTransfer.effectAllowed = 'move'
                        }}
                        title={`${labelOf(t.type)} (${t.type})`}
                        // Pointer hover and keyboard selection share one highlight; long names truncate.
                        className="cursor-grab gap-2.5 py-2 transition-colors hover:bg-muted active:cursor-grabbing"
                      >
                        <span className="grid size-7 shrink-0 place-items-center rounded-md border bg-background">
                          <NodeIcon type={t.type} icon={t.icon} className="size-4" />
                        </span>
                        <span className="flex min-w-0 flex-1 flex-col">
                          <span className="truncate leading-tight">{labelOf(t.type)}</span>
                          <span className="truncate font-mono text-[10px] leading-tight text-muted-foreground">
                            {t.type}
                          </span>
                        </span>
                      </CommandItem>
                    )
                  })}
                </CommandGroup>
              )
            )
          })}
        </CommandList>
      </Command>
    </div>
  )
}
