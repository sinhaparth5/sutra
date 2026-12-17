import { useSyncExternalStore } from 'react'

/** Extra breadcrumb segment a page can set, e.g. the editor's workflow name + unsaved dot. */
export type Crumb = { title: string; dirty?: boolean; onRename?: (title: string) => void } | null

let crumb: Crumb = null
const listeners = new Set<() => void>()
export const setCrumb = (c: Crumb) => {
  if (c?.title === crumb?.title && c?.dirty === crumb?.dirty && c?.onRename === crumb?.onRename) return
  crumb = c
  for (const l of listeners) l()
}
const subscribe = (l: () => void) => (listeners.add(l), () => void listeners.delete(l))
export const useCrumb = () => useSyncExternalStore(subscribe, () => crumb)
