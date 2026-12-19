import { Link, useRouterState } from '@tanstack/react-router'
import { BookOpen, ChevronsUpDown, LogOut, Search, Settings } from 'lucide-react'

import { Logo } from '@/components/auth-layout'
import {
  DropdownMenu,
  DropdownMenuContent,
  DropdownMenuItem,
  DropdownMenuLabel,
  DropdownMenuSeparator,
  DropdownMenuTrigger,
} from '@/components/ui/dropdown-menu'
import {
  Sidebar,
  SidebarContent,
  SidebarFooter,
  SidebarGroup,
  SidebarGroupLabel,
  SidebarHeader,
  SidebarMenu,
  SidebarMenuButton,
  SidebarMenuItem,
} from '@/components/ui/sidebar'
import { api } from '@/lib/api'
import { isActive, nav } from '@/lib/nav'
import { useMe } from '@/lib/queries'
import { useTelemetry } from '@/lib/telemetry'
import { cn } from '@/lib/utils'

const engine = {
  connecting: { dot: 'bg-muted-foreground animate-pulse', label: 'Connecting…' },
  live: { dot: 'bg-success', label: 'Engine healthy' },
  offline: { dot: 'bg-destructive animate-pulse', label: 'Engine unreachable' },
}

export function AppSidebar({ onSearch }: { onSearch: () => void }) {
  const pathname = useRouterState({ select: (s) => s.location.pathname })
  const conn = engine[useTelemetry()]
  const { data: me } = useMe()
  const name = me?.name || 'admin'

  return (
    <Sidebar variant="inset">
      <SidebarHeader className="gap-4 pt-3">
        <div className="flex items-center justify-between px-1">
          <Logo className="[&_img]:size-7 [&_span]:text-lg" />
          <span className="rounded-full bg-brand-soft px-2 py-0.5 font-mono text-[10px] font-medium text-brand">
            v{__SUTRA_VERSION__}
          </span>
        </div>
        <button
          type="button"
          onClick={onSearch}
          className="flex h-9 items-center gap-2 rounded-lg border bg-background px-2.5 text-sm text-muted-foreground shadow-xs outline-none hover:text-foreground focus-visible:ring-2 focus-visible:ring-ring"
        >
          <Search className="size-4" />
          Search
          <kbd className="ml-auto rounded border px-1 font-mono text-[10px]">⌘K</kbd>
        </button>
      </SidebarHeader>

      <SidebarContent>
        {nav.map((group) => (
          <SidebarGroup key={group.label}>
            <SidebarGroupLabel className="label-mono">{group.label}</SidebarGroupLabel>
            <SidebarMenu>
              {group.items.map((item) => (
                <SidebarMenuItem key={item.to}>
                  <SidebarMenuButton
                    asChild
                    isActive={isActive(pathname, item.to)}
                    className="data-[active=true]:bg-background data-[active=true]:shadow-xs data-[active=true]:[&>svg]:text-brand"
                  >
                    <Link to={item.to}>
                      <item.icon />
                      <span>{item.title}</span>
                    </Link>
                  </SidebarMenuButton>
                </SidebarMenuItem>
              ))}
            </SidebarMenu>
          </SidebarGroup>
        ))}
      </SidebarContent>

      <SidebarFooter className="gap-3">
        <div role="status" className="rounded-lg border bg-background p-2.5 shadow-xs">
          <div className="flex items-center gap-2 text-sm font-medium">
            <span className={cn('size-2 rounded-full', conn.dot)} />
            {conn.label}
          </div>
          <div className="mt-0.5 truncate font-mono text-[11px] text-muted-foreground">{location.host}</div>
        </div>
        <DropdownMenu>
          <DropdownMenuTrigger className="flex w-full items-center gap-2.5 rounded-lg p-1.5 text-left outline-none hover:bg-sidebar-accent focus-visible:ring-2 focus-visible:ring-ring">
            <span className="grid size-8 shrink-0 place-items-center rounded-full bg-brand font-semibold text-white uppercase">
              {name[0]}
            </span>
            <span className="min-w-0 flex-1 leading-tight">
              <span className="block truncate text-sm font-medium">{name}</span>
              <span className="block truncate text-xs text-muted-foreground">
                {me?.email || 'Administrator'}
              </span>
            </span>
            <ChevronsUpDown className="size-4 text-muted-foreground" />
          </DropdownMenuTrigger>
          <DropdownMenuContent side="top" align="start" className="w-(--radix-dropdown-menu-trigger-width)">
            <DropdownMenuLabel className="text-xs text-muted-foreground">
              Signed in as {name}
            </DropdownMenuLabel>
            <DropdownMenuItem asChild>
              <Link to="/settings">
                <Settings /> Account settings
              </Link>
            </DropdownMenuItem>
            <DropdownMenuItem asChild>
              <a href="https://github.com/sinhaparth5/sutra#readme" target="_blank" rel="noreferrer">
                <BookOpen /> Help and docs
              </a>
            </DropdownMenuItem>
            <DropdownMenuSeparator />
            <DropdownMenuItem onSelect={() => void api.logout().finally(() => location.assign('/login'))}>
              <LogOut /> Log out
            </DropdownMenuItem>
          </DropdownMenuContent>
        </DropdownMenu>
      </SidebarFooter>
    </Sidebar>
  )
}
