import type { LucideIcon } from 'lucide-react'
import { useEffect, useSyncExternalStore } from 'react'

/** A command a page adds to the Ctrl+K palette while it is mounted (the editor's Run, Save…). */
export type PageCommand = { id: string; label: string; group: string; icon?: LucideIcon; run: () => void }

let current: PageCommand[] = []
const subs = new Set<() => void>()
const set = (cmds: PageCommand[]) => {
  current = cmds
  for (const f of subs) f()
}
const subscribe = (f: () => void) => {
  subs.add(f)
  return () => void subs.delete(f)
}

export const usePageCommands = () => useSyncExternalStore(subscribe, () => current)

/** Registers `cmds` while the caller is mounted. Pass `[]` to register none. */
export function useRegisterCommands(cmds: PageCommand[]) {
  // Re-set every render so the commands' closures see the caller's current state.
  useEffect(() => set(cmds))
  useEffect(() => () => set([]), [])
}
