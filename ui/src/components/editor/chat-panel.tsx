import { MessageCircle, RotateCcw, SendHorizontal } from 'lucide-react'
import { useState } from 'react'

import { Button } from '@/components/ui/button'
import { Sheet, SheetContent, SheetDescription, SheetHeader, SheetTitle } from '@/components/ui/sheet'
import { Textarea } from '@/components/ui/textarea'
import { cn } from '@/lib/utils'

type Message = { role: 'user' | 'bot' | 'error'; text: string }

// crypto.randomUUID needs a secure context; the editor may be served over plain http.
const newSession = () =>
  Array.from(crypto.getRandomValues(new Uint8Array(16)), (b) => b.toString(16).padStart(2, '0')).join('')

/**
 * Chats with the workflow's chatTrigger through its /chat-test URL; each message is a test run the
 * editor follows. `listen` (re)opens the 120 s test listener and returns that URL and when it ends.
 */
export function ChatPanel({
  open,
  onOpenChange,
  listen,
}: {
  open: boolean
  onOpenChange: (open: boolean) => void
  listen: () => Promise<{ path: string; expiresAt: string }>
}) {
  const [messages, setMessages] = useState<Message[]>([])
  const [session, setSession] = useState(newSession)
  const [target, setTarget] = useState<{ path: string; expiresAt: string }>()
  const [draft, setDraft] = useState('')
  const [busy, setBusy] = useState(false)
  const add = (m: Message) => setMessages((ms) => [...ms, m])

  const send = async () => {
    const text = draft.trim()
    if (!text || busy) return
    setDraft('')
    add({ role: 'user', text })
    setBusy(true)
    try {
      // A few seconds of slack: the listener must still be open when the message arrives.
      let t = target
      if (!t || Date.parse(t.expiresAt) - Date.now() < 5000) setTarget((t = await listen()))
      const res = await fetch(t.path, {
        method: 'POST',
        headers: { 'Content-Type': 'application/json' },
        body: JSON.stringify({ sessionId: session, message: text }),
      })
      const body = (await res.json().catch(() => ({}))) as { reply?: unknown; error?: { message?: string } }
      add(
        res.ok
          ? { role: 'bot', text: String(body.reply ?? '') }
          : { role: 'error', text: body.error?.message ?? `Request failed (${res.status})` },
      )
    } catch (e) {
      add({ role: 'error', text: e instanceof Error ? e.message : 'Request failed' })
    } finally {
      setBusy(false)
    }
  }

  return (
    <Sheet open={open} onOpenChange={onOpenChange}>
      <SheetContent className="w-full gap-0 sm:max-w-md">
        <SheetHeader>
          <SheetTitle className="flex items-center gap-2">
            <MessageCircle className="size-4" /> Chat
          </SheetTitle>
          <SheetDescription>
            Each message runs the workflow from its chat trigger, saving unsaved edits first.
          </SheetDescription>
        </SheetHeader>
        <div
          className="flex min-h-0 flex-1 flex-col gap-3 overflow-y-auto border-y p-4"
          role="log"
          aria-label="Chat messages"
        >
          {messages.length === 0 && (
            <p className="text-sm text-muted-foreground">Send a message to test the workflow.</p>
          )}
          {messages.map((m, i) => (
            <div
              key={i}
              className={cn(
                'max-w-[90%] rounded-lg px-3 py-2 text-sm whitespace-pre-wrap',
                m.role === 'user' ? 'self-end bg-primary text-primary-foreground' : 'self-start bg-muted',
                m.role === 'error' && 'text-destructive',
              )}
            >
              {m.text}
            </div>
          ))}
          {busy && <div className="self-start text-sm text-muted-foreground">…</div>}
        </div>
        <form
          className="flex items-end gap-2 p-4"
          onSubmit={(e) => {
            e.preventDefault()
            void send()
          }}
        >
          <Textarea
            aria-label="Message"
            rows={2}
            value={draft}
            onChange={(e) => setDraft(e.target.value)}
            onKeyDown={(e) => {
              if (e.key === 'Enter' && !e.shiftKey) {
                e.preventDefault()
                void send()
              }
            }}
            placeholder="Type a message"
            className="min-h-0 resize-none"
          />
          <div className="flex flex-col gap-1">
            <Button type="submit" size="icon" aria-label="Send" disabled={busy || !draft.trim()}>
              <SendHorizontal />
            </Button>
            <Button
              type="button"
              variant="ghost"
              size="icon"
              aria-label="New session"
              title="New session"
              onClick={() => {
                setMessages([])
                setSession(newSession())
              }}
            >
              <RotateCcw />
            </Button>
          </div>
        </form>
      </SheetContent>
    </Sheet>
  )
}
