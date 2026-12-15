// Monaco, bundled: loaded lazily (React.lazy) so the canvas doesn't pay for it, and never from a CDN.
import Editor, { loader } from '@monaco-editor/react'
// ponytail: the full build with every language (~4 MB, lazy chunk); trim to editor.api + js/json
// contributions if the embedded binary's size starts to matter.
import * as monaco from 'monaco-editor'
import { useTheme } from 'next-themes'

// monaco-editor starts its own workers (new URL(..., import.meta.url)); Vite bundles them.
loader.config({ monaco })

// What expressions and Code nodes see (engine/include/runtime/expr.hpp, core/code.cpp).
monaco.typescript.javascriptDefaults.addExtraLib(
  `interface SutraItem { json: any; binary?: { key: string; mimeType: string; fileName: string; size: number }; pairedItem?: { item: number; input: number } }
interface SutraNode { json: any; binary: SutraItem['binary']; all(): SutraItem[]; first(): SutraItem; last(): SutraItem }
interface SutraTime extends String { toMillis(): number }
/** The current item's JSON. */
declare const $json: any
declare const $binary: SutraItem['binary']
declare const $itemIndex: number
/** Items on input 0. */
declare const $input: { all(): SutraItem[]; first(): SutraItem; last(): SutraItem; item: SutraItem }
/** A node that already ran in this execution, by name. */
declare const $node: Record<string, SutraNode>
/** Only variables listed in SUTRA_EXPR_ENV_ALLOWLIST. */
declare const $env: Record<string, string | undefined>
declare const $now: SutraTime
declare const $today: SutraTime
declare const $execution: { id: string; mode: string }
declare const $workflow: { id: string; name: string }
/** Code node, run once for all items: a mutable copy of the input items. Return items or plain objects. */
declare let items: SutraItem[]`,
  'file:///sutra.d.ts',
)
// The Code body is a function body: a top-level return is fine.
monaco.typescript.javascriptDefaults.setDiagnosticsOptions({ diagnosticCodesToIgnore: [1108] })

export default function CodeEditor(props: {
  value: string
  onChange: (v: string) => void
  language: 'javascript' | 'json'
  height: number
  label: string
}) {
  const { resolvedTheme } = useTheme()
  return (
    <div className="overflow-hidden rounded-lg border" aria-label={props.label}>
      <Editor
        height={props.height}
        language={props.language}
        value={props.value}
        onChange={(v) => props.onChange(v ?? '')}
        theme={resolvedTheme === 'dark' ? 'vs-dark' : 'vs'}
        options={{
          minimap: { enabled: false },
          fontSize: 12,
          lineNumbers: props.language === 'json' ? 'off' : 'on',
          scrollBeyondLastLine: false,
          tabSize: 2,
          automaticLayout: true,
        }}
      />
    </div>
  )
}
