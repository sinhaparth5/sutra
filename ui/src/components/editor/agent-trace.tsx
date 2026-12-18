type Call = {
  iteration: number
  name: string
  input: unknown
  output?: unknown
  error?: string
  durationMs?: number
}
type AgentRun = {
  text?: string
  toolCalls: Call[]
  iterations?: number
  usage?: { inputTokens: number; outputTokens: number }
}

/** An aiAgent output item: {text, toolCalls, iterations, usage}. */
export const isAgentRun = (v: unknown): v is AgentRun =>
  !!v && typeof v === 'object' && Array.isArray((v as AgentRun).toolCalls) && 'usage' in v

const pretty = (v: unknown) => JSON.stringify(v, null, 2)

/** Each agent item as its tool calls, in order (expand one for its input and result), then the answer. */
export function AgentTrace({ items }: { items: unknown[] }) {
  const runs = items.filter(isAgentRun)
  if (!runs.length) return null
  return (
    <section aria-label="Agent trace" className="flex flex-col gap-2 text-xs">
      {/* ponytail: the first 20 items; the rest are in the data view below. */}
      {runs.slice(0, 20).map((r, i) => (
        <div key={i} className="flex flex-col gap-1.5 rounded-md border p-2">
          <p className="text-muted-foreground">
            {runs.length > 1 && `item ${i} · `}
            {r.iterations ?? '?'} model calls · {r.toolCalls.length} tool calls · {r.usage?.inputTokens ?? 0}{' '}
            in / {r.usage?.outputTokens ?? 0} out tokens
          </p>
          {r.toolCalls.map((c, j) => (
            <details key={j} className="rounded border">
              <summary className="cursor-pointer px-2 py-1 font-mono">
                {c.iteration}. {c.name}{' '}
                {c.error ? (
                  <span className="text-destructive">failed</span>
                ) : (
                  <span className="text-success">ok</span>
                )}
                {c.durationMs !== undefined && (
                  <span className="text-muted-foreground"> · {c.durationMs} ms</span>
                )}
              </summary>
              <div className="flex flex-col gap-1 px-2 pb-2">
                <span className="font-medium">Input</span>
                <pre className="overflow-auto rounded bg-muted p-1.5">{pretty(c.input)}</pre>
                <span className="font-medium">{c.error ? 'Error' : 'Result'}</span>
                <pre
                  className={`max-h-48 overflow-auto rounded p-1.5 break-all whitespace-pre-wrap ${c.error ? 'bg-destructive/10 text-destructive' : 'bg-muted'}`}
                >
                  {c.error ?? pretty(c.output)}
                </pre>
              </div>
            </details>
          ))}
          <div>
            <span className="font-medium">Answer</span>
            <p className="whitespace-pre-wrap">{r.text || '—'}</p>
          </div>
        </div>
      ))}
    </section>
  )
}
