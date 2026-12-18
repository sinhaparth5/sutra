import { NodeResizer, NodeToolbar, useReactFlow, type NodeProps } from '@xyflow/react'
import { memo, useContext, useState } from 'react'

import { EditableContext, noteColors, type NoteColor, type NoteNode as Note } from '@/lib/graph'
import { markdown, type Block as MdBlock, type Inline } from '@/lib/markdown'
import { cn } from '@/lib/utils'

const bg: Record<NoteColor, string> = {
  yellow: 'bg-note-yellow',
  blue: 'bg-note-blue',
  green: 'bg-note-green',
  pink: 'bg-note-pink',
  purple: 'bg-note-purple',
}

function Text({ v }: { v: Inline[] }) {
  return v.map((x, i) =>
    x.t === 'b' ? (
      <strong key={i}>{x.v}</strong>
    ) : x.t === 'i' ? (
      <em key={i}>{x.v}</em>
    ) : x.t === 'code' ? (
      <code key={i} className="rounded bg-foreground/10 px-1 font-mono text-[0.9em]">
        {x.v}
      </code>
    ) : x.t === 'a' ? (
      <a key={i} href={x.href} target="_blank" rel="noreferrer" className="nodrag underline">
        {x.v}
      </a>
    ) : (
      x.v
    ),
  )
}

function Block({ b }: { b: MdBlock }) {
  if ('v' in b)
    return (
      <p className={b.t === 'h' ? 'font-semibold' : undefined}>
        <Text v={b.v} />
      </p>
    )
  const List = b.t
  return (
    <List>
      {b.items.map((it, j) => (
        <li key={j}>
          <Text v={it} />
        </li>
      ))}
    </List>
  )
}

/** A sticky note: markdown at rest, a textarea on double-click; resizable and recolorable when selected. */
export const NoteNode = memo(function NoteNode({ id, data, selected }: NodeProps<Note>) {
  const { updateNodeData } = useReactFlow()
  const editable = useContext(EditableContext)
  const [editing, setEditing] = useState(false)
  return (
    <div
      data-testid="note"
      className={cn(
        'size-full overflow-hidden rounded-lg border border-foreground/10 p-3 text-sm text-foreground shadow-sm',
        bg[data.color],
        selected && 'ring-2 ring-ring',
      )}
      onDoubleClick={() => editable && setEditing(true)}
    >
      <NodeResizer isVisible={selected && editable} minWidth={120} minHeight={60} />
      <NodeToolbar
        isVisible={selected && editable}
        className="flex gap-1 rounded-md border bg-popover p-1 shadow"
      >
        {noteColors.map((c) => (
          <button
            key={c}
            type="button"
            aria-label={`Note color ${c}`}
            aria-pressed={c === data.color}
            className={cn(
              'size-5 rounded-full border border-foreground/20',
              bg[c],
              c === data.color && 'ring-2 ring-ring',
            )}
            onClick={() => updateNodeData(id, { color: c })}
          />
        ))}
      </NodeToolbar>
      {editing ? (
        <textarea
          aria-label="Note text"
          autoFocus
          className="nodrag nowheel size-full resize-none bg-transparent font-mono text-xs outline-none"
          defaultValue={data.text}
          onBlur={(e) => {
            updateNodeData(id, { text: e.target.value })
            setEditing(false)
          }}
          onKeyDown={(e) => e.key === 'Escape' && e.currentTarget.blur()}
        />
      ) : (
        <div className="flex flex-col gap-1.5 break-words [&_ol]:list-decimal [&_ol]:pl-5 [&_ul]:list-disc [&_ul]:pl-5">
          {data.text ? (
            markdown(data.text).map((b, i) => <Block key={i} b={b} />)
          ) : (
            <p className="text-muted-foreground">Double-click to write a note</p>
          )}
        </div>
      )}
    </div>
  )
})
