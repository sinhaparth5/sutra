/** The markdown a canvas note renders: headings, paragraphs, lists; bold, italics, code, links. */
export type Inline = { t: 'text' | 'b' | 'i' | 'code'; v: string } | { t: 'a'; v: string; href: string }
export type Block = { t: 'p' | 'h'; v: Inline[] } | { t: 'ul' | 'ol'; items: Inline[][] }

// ponytail: no nesting (bold inside a link stays literal) and no code blocks; swap in a real
// markdown library if notes outgrow it.
const inlineRe =
  /\*\*(.+?)\*\*|`([^`]+)`|\[([^\]]+)\]\((https?:\/\/[^\s)]+|mailto:[^\s)]+)\)|(?<!\w)([*_])(\S(?:.*?\S)?)\5(?!\w)/g

export function inline(s: string): Inline[] {
  const out: Inline[] = []
  let at = 0
  for (const m of s.matchAll(inlineRe)) {
    if (m.index > at) out.push({ t: 'text', v: s.slice(at, m.index) })
    if (m[1] !== undefined) out.push({ t: 'b', v: m[1] })
    else if (m[2] !== undefined) out.push({ t: 'code', v: m[2] })
    else if (m[3] !== undefined) out.push({ t: 'a', v: m[3], href: m[4]! })
    else out.push({ t: 'i', v: m[6]! })
    at = m.index + m[0].length
  }
  if (at < s.length) out.push({ t: 'text', v: s.slice(at) })
  return out
}

export function markdown(src: string): Block[] {
  const blocks: Block[] = []
  let para: string[] = []
  const flush = () => {
    if (para.length) blocks.push({ t: 'p', v: inline(para.join(' ')) })
    para = []
  }
  for (const line of src.split('\n')) {
    const item = /^\s*(?:([-*+])|\d+[.)])\s+(.*)$/.exec(line)
    const heading = /^#{1,6}\s+(.*)$/.exec(line)
    if (item) {
      flush()
      const t = item[1] ? 'ul' : 'ol'
      const last = blocks.at(-1)
      if (last?.t === t) last.items.push(inline(item[2]!))
      else blocks.push({ t, items: [inline(item[2]!)] })
    } else if (heading) {
      flush()
      blocks.push({ t: 'h', v: inline(heading[1]!) })
    } else if (line.trim()) para.push(line.trim())
    else flush()
  }
  flush()
  return blocks
}
