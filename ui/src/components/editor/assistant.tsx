import { useQuery } from '@tanstack/react-query'
import { Link } from '@tanstack/react-router'
import { Check, SendHorizontal, Sparkles, X } from 'lucide-react'
import { useEffect, useRef, useState, type FormEvent } from 'react'

import { Badge } from '@/components/ui/badge'
import { Button } from '@/components/ui/button'
import { Sheet, SheetContent, SheetDescription, SheetHeader, SheetTitle } from '@/components/ui/sheet'
import { Textarea } from '@/components/ui/textarea'
import { api, type AssistantReply, type Definition } from '@/lib/api'
import { assistantSettingsQuery } from '@/lib/queries'
import { cn } from '@/lib/utils'
import { diffDefinitions } from '@/lib/versions'

type Proposal = NonNullable<AssistantReply['proposal']>
type Message = {
  role: 'user' | 'assistant'
  content: string
  proposal?: Proposal
  state?: 'applied' | 'discarded'
  error?: boolean
}

/** Nodes that run code, commands or requests the model chose: flagged for a closer look. */
const RISKY = new Set(['code', 'executeCommand', 'httpRequest'])

// Chat history lives in this browser tab only (sessionStorage), never on the server.
const storageKey = (id: string) => `sutra.assistant.${id}`
const load = (id: string): Message[] => {
  try {
    return JSON.parse(sessionStorage.getItem(storageKey(id)) ?? '[]') as Message[]
  } catch {
    return []
  }
}

/** The chat side sheet: describe a change, review the proposed diff, Apply or Discard it. */
export function Assistant({
  workflowId,
  definition,
  open,
  onOpenChange,
  onApply,
}: {
  workflowId: string
  definition: Definition
  open: boolean
  onOpenChange: (open: boolean) => void
  /** Puts the definition on the canvas (through the undo history, unsaved). */
  onApply: (def: Definition) => void
}) {
  const settings = useQuery({ ...assistantSettingsQuery(), enabled: open }).data
  const [messages, setMessages] = useState(() => load(workflowId))
  const [draft, setDraft] = useState('')
  const [busy, setBusy] = useState(false)
  const end = useRef<HTMLDivElement>(null)
  useEffect(() => {
    sessionStorage.setItem(storageKey(workflowId), JSON.stringify(messages))
    end.current?.scrollIntoView?.({ block: 'end' })
  }, [messages, workflowId])

  const send = async (e: FormEvent) => {
    e.preventDefault()
    const text = draft.trim()
    if (!text || busy) return
    const next: Message[] = [...messages, { role: 'user', content: text }]
    setMessages(next)
    setDraft('')
    setBusy(true)
    try {
      const r = await api.askAssistant({
        definition,
        // Errors stay on screen but are not sent back as part of the chat.
        messages: next.filter((m) => !m.error).map((m) => ({ role: m.role, content: m.content })),
      })
      setMessages((ms) => [
        ...ms,
        { role: 'assistant', content: r.reply, ...(r.proposal && { proposal: r.proposal }) },
      ])
    } catch (err) {
      setMessages((ms) => [
        ...ms,
        { role: 'assistant', content: err instanceof Error ? err.message : String(err), error: true },
      ])
    } finally {
      setBusy(false)
    }
  }

  const decide = (i: number, state: 'applied' | 'discarded') => {
    const m = messages[i]
    if (state === 'applied' && m?.proposal) onApply(m.proposal.definition)
    setMessages((ms) => ms.map((x, j) => (j === i ? { ...x, state } : x)))
  }

  const ready = !!settings?.model
  return (
    <Sheet open={open} onOpenChange={onOpenChange}>
      <SheetContent className="w-full gap-0 sm:max-w-md">
        <SheetHeader>
          <SheetTitle className="flex items-center gap-2">
            <Sparkles className="size-4" /> Assistant
          </SheetTitle>
          <SheetDescription>
            Describe what to build or change. Nothing changes until you apply it, and nothing is saved until
            you save.
          </SheetDescription>
        </SheetHeader>
        <div className="flex min-h-0 flex-1 flex-col gap-3 overflow-y-auto border-y p-4" aria-label="Chat">
          {settings && !ready && (
            <p className="text-sm text-muted-foreground">
              Choose a model in{' '}
              <Link to="/settings" className="underline">
                Settings → Assistant
              </Link>{' '}
              first. Anthropic and OpenAI need an API key in{' '}
              <Link to="/credentials" className="underline">
                Credentials
              </Link>
              ; Ollama needs none.
            </p>
          )}
          {ready && messages.length === 0 && (
            <p className="text-sm text-muted-foreground">
              For example: “Every weekday at 9, fetch new GitHub issues and post a summary to Slack.”
            </p>
          )}
          {messages.map((m, i) => (
            <div
              key={i}
              className={cn(
                'max-w-[90%] rounded-lg px-3 py-2 text-sm whitespace-pre-wrap',
                m.role === 'user' ? 'self-end bg-primary text-primary-foreground' : 'self-start bg-muted',
                m.error && 'text-destructive',
              )}
            >
              {m.content}
              {m.proposal && (
                <ProposalCard
                  current={definition}
                  proposal={m.proposal}
                  state={m.state}
                  onApply={() => decide(i, 'applied')}
                  onDiscard={() => decide(i, 'discarded')}
                />
              )}
            </div>
          ))}
          {busy && <p className="self-start text-sm text-muted-foreground">Thinking…</p>}
          <div ref={end} />
        </div>
        <form onSubmit={(e) => void send(e)} className="flex items-end gap-2 p-4">
          <Textarea
            aria-label="Message"
            value={draft}
            disabled={!ready}
            onChange={(e) => setDraft(e.target.value)}
            onKeyDown={(e) => {
              if (e.key === 'Enter' && !e.shiftKey) {
                e.preventDefault()
                e.currentTarget.form?.requestSubmit()
              }
            }}
            placeholder="Describe the workflow…"
            className="max-h-40 min-h-10"
          />
          <Button type="submit" size="icon" aria-label="Send" disabled={!ready || busy || !draft.trim()}>
            <SendHorizontal />
          </Button>
        </form>
      </SheetContent>
    </Sheet>
  )
}

function ProposalCard({
  current,
  proposal,
  state,
  onApply,
  onDiscard,
}: {
  current: Definition
  proposal: Proposal
  state?: 'applied' | 'discarded'
  onApply: () => void
  onDiscard: () => void
}) {
  const { added, removed, changed, edges } = diffDefinitions(current, proposal.definition)
  const risky = [...added, ...changed.map((c) => c.node)].filter((n) => RISKY.has(n.type))
  const names = (ns: { name: string; type: string }[]) =>
    ns.map((n) => (
      <span key={n.name} className="mr-1 inline-flex items-center gap-1">
        {n.name}
        {RISKY.has(n.type) && (
          <Badge variant="outline" className="border-warning text-warning">
            review
          </Badge>
        )}
      </span>
    ))
  return (
    <div className="mt-2 space-y-1 rounded-md border bg-background p-3 text-foreground" aria-label="Proposal">
      {added.length > 0 && (
        <p>
          <span className="text-success">Add</span> {names(added)}
        </p>
      )}
      {removed.length > 0 && (
        <p>
          <span className="text-destructive">Remove</span> {names(removed)}
        </p>
      )}
      {changed.length > 0 && (
        <p>
          <span className="text-warning">Change</span> {names(changed.map((c) => c.node))}
        </p>
      )}
      {(edges.added > 0 || edges.removed > 0) && (
        <p className="text-muted-foreground">
          Connections: +{edges.added} −{edges.removed}
        </p>
      )}
      {risky.length > 0 && (
        <p className="text-xs text-warning">
          Check the Code, Command and HTTP nodes before you run this workflow.
        </p>
      )}
      {state ? (
        <p className="text-xs text-muted-foreground">{state === 'applied' ? 'Applied' : 'Discarded'}</p>
      ) : (
        <div className="flex gap-2 pt-1">
          <Button size="sm" onClick={onApply}>
            <Check /> Apply
          </Button>
          <Button size="sm" variant="ghost" onClick={onDiscard}>
            <X /> Discard
          </Button>
        </div>
      )}
    </div>
  )
}
