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
    <div className="w-72 overflow-hidden rounded-lg border bg-popover shadow-lg">
      <div className="flex items-center justify-between border-b px-3 py-2">
        <span className="label-mono">Add node</span>
        <Button variant="ghost" size="icon-xs" aria-label="Close" onClick={onClose}>
          <X />
        </Button>
      </div>
      <Command>
        <CommandInput placeholder="Search nodes…" autoFocus />
        <CommandList className="max-h-96">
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
                        className="cursor-grab"
                      >
                        <NodeIcon type={t.type} icon={t.icon} className="size-4" />
                        {labelOf(t.type)}
                        <span className="ml-auto font-mono text-[10px] text-muted-foreground">{t.type}</span>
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
