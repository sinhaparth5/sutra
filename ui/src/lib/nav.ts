import {
  CalendarClock,
  Database,
  History,
  KeyRound,
  LayoutDashboard,
  Puzzle,
  Settings,
  Workflow,
  type LucideIcon,
} from 'lucide-react'

export type NavItem = { title: string; to: string; icon: LucideIcon }
export type NavGroup = { label: string; items: NavItem[] }

export const nav: NavGroup[] = [
  {
    label: 'Automation',
    items: [
      { title: 'Overview', to: '/', icon: LayoutDashboard },
      { title: 'Workflows', to: '/workflows', icon: Workflow },
      { title: 'Executions', to: '/executions', icon: History },
      { title: 'Schedules', to: '/schedules', icon: CalendarClock },
      { title: 'Data tables', to: '/tables', icon: Database },
    ],
  },
  {
    label: 'Configuration',
    items: [
      { title: 'Credentials', to: '/credentials', icon: KeyRound },
      { title: 'Integrations', to: '/integrations', icon: Puzzle },
      { title: 'Settings', to: '/settings', icon: Settings },
    ],
  },
]

export function isActive(pathname: string, to: string) {
  return to === '/' ? pathname === '/' : pathname === to || pathname.startsWith(`${to}/`)
}

/** Group + item for the current path, used by the breadcrumb. */
export function findNav(pathname: string) {
  for (const group of nav)
    for (const item of group.items) if (isActive(pathname, item.to)) return { group, item }
  return undefined
}
