import { Dialog, DialogContent, DialogDescription, DialogHeader, DialogTitle } from '@/components/ui/dialog'

const mod = /Mac|iPhone|iPad/.test(navigator.userAgent) ? '⌘' : 'Ctrl'

const list: [string[], string][] = [
  [[mod, 'K'], 'Command palette: jump anywhere, go to a node'],
  [[mod, 'S'], 'Save'],
  [[mod, 'Enter'], 'Test run (saves first)'],
  [[mod, 'Z'], 'Undo'],
  [[mod, 'Shift', 'Z'], 'Redo'],
  [[mod, 'C'], 'Copy selected nodes and notes'],
  [[mod, 'V'], 'Paste'],
  [['Delete'], 'Delete selection'],
  [['Tab'], 'Add node'],
  [['Shift', 'L'], 'Auto-layout'],
  [['Shift', 'N'], 'Add sticky note'],
  [['D'], 'Toggle disabled'],
  [['Right-click'], 'Node, connection or canvas menu'],
  [['?'], 'This cheat sheet'],
]

export function Shortcuts(props: { open: boolean; onOpenChange: (open: boolean) => void }) {
  return (
    <Dialog {...props}>
      <DialogContent className="sm:max-w-sm">
        <DialogHeader>
          <DialogTitle>Keyboard shortcuts</DialogTitle>
          <DialogDescription>Shortcuts pause while you type in a field.</DialogDescription>
        </DialogHeader>
        <dl className="grid grid-cols-[1fr_auto] gap-x-4 gap-y-2 text-sm">
          {list.map(([keys, what]) => (
            <div key={what} className="contents">
              <dt className="text-muted-foreground">{what}</dt>
              <dd className="flex gap-1">
                {keys.map((k) => (
                  <kbd key={k} className="rounded border bg-muted px-1.5 font-mono text-xs">
                    {k}
                  </kbd>
                ))}
              </dd>
            </div>
          ))}
        </dl>
      </DialogContent>
    </Dialog>
  )
}
