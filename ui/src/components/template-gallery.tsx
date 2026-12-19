import { Dialog, DialogContent, DialogDescription, DialogHeader, DialogTitle } from '@/components/ui/dialog'
import { NodeIcon } from '@/components/node-icon'
import { Badge } from '@/components/ui/badge'
import { useNodeTypes } from '@/lib/queries'
import { templates, type Template } from '@/lib/templates'

/** A card grid of ready-made workflows; `onPick` decides what choosing one does. */
export function TemplateGallery({
  open,
  onOpenChange,
  onPick,
}: {
  open: boolean
  onOpenChange: (open: boolean) => void
  onPick: (t: Template) => void
}) {
  const { data: types = [] } = useNodeTypes()
  const byType = new Map(types.map((t) => [t.type, t]))
  return (
    <Dialog open={open} onOpenChange={onOpenChange}>
      <DialogContent className="max-h-[85vh] overflow-y-auto sm:max-w-4xl">
        <DialogHeader>
          <DialogTitle>Start from a template</DialogTitle>
          <DialogDescription>
            Each one comes with a note on the canvas explaining its setup.
          </DialogDescription>
        </DialogHeader>
        <div className="grid gap-3 sm:grid-cols-2">
          {templates.map((t) => {
            const kinds = [...new Set(t.workflow.nodes.map((n) => n.type))]
            const creds = [...new Set(kinds.map((k) => byType.get(k)?.credentialType).filter(Boolean))]
            return (
              <button
                key={t.slug}
                type="button"
                onClick={() => onPick(t)}
                className="flex flex-col gap-2 rounded-3xl bg-card ring-1 ring-foreground/5 p-4 text-left transition-colors outline-none hover:border-primary/60 focus-visible:ring-[3px] focus-visible:ring-ring/50"
              >
                <div className="flex items-center gap-1.5">
                  {kinds.map((k) => (
                    <span key={k} title={byType.get(k)?.displayName ?? k} className="rounded-md border p-1">
                      <NodeIcon type={k} icon={byType.get(k)?.icon} className="size-4" />
                    </span>
                  ))}
                </div>
                <span className="font-medium">{t.workflow.name}</span>
                <span className="text-sm text-muted-foreground">{t.description}</span>
                {!!creds.length && (
                  <span className="mt-auto flex flex-wrap items-center gap-1 pt-1 text-xs text-muted-foreground">
                    Needs
                    {creds.map((c) => (
                      <Badge key={c} variant="outline" className="font-mono text-[11px]">
                        {c}
                      </Badge>
                    ))}
                  </span>
                )}
              </button>
            )
          })}
        </div>
      </DialogContent>
    </Dialog>
  )
}
