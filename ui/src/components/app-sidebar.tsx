import { Link, useRouterState } from '@tanstack/react-router'
import { ArrowDownLeft, ArrowUpRight, BookOpen, LogOut, Search, Settings } from 'lucide-react'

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
  useSidebar,
} from '@/components/ui/sidebar'
import { Tooltip, TooltipContent, TooltipTrigger } from '@/components/ui/tooltip'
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

// Rail look from designs/: round icon buttons, the active one filled lime.
const item =
  'h-10 rounded-full px-3 group-data-[collapsible=icon]:size-10! group-data-[collapsible=icon]:justify-center [&_svg]:size-[18px]! data-[active=true]:bg-brand data-[active=true]:text-brand-foreground data-[active=true]:hover:bg-brand/85'
const hideCollapsed = 'group-data-[collapsible=icon]:hidden'

export function AppSidebar({ onSearch }: { onSearch: () => void }) {
  const pathname = useRouterState({ select: (s) => s.location.pathname })
  const conn = engine[useTelemetry()]
  const { data: me } = useMe()
  const { state, toggleSidebar, isMobile } = useSidebar()
  const name = me?.name || 'admin'
  const collapsed = state === 'collapsed' && !isMobile

  return (
    <Sidebar variant="inset" collapsible="icon">
      <SidebarHeader className="items-center gap-4 pt-3 group-data-[collapsible=icon]:px-0">
        <div className="flex w-full items-center justify-between gap-2 px-1 group-data-[collapsible=icon]:flex-col group-data-[collapsible=icon]:justify-center">
          <Link to="/" className="flex items-center gap-2.5" aria-label="sutra home">
            <img src="/favicon.svg" alt="" className="size-8" />
            <span className={cn('text-lg font-semibold tracking-tight', hideCollapsed)}>sutra</span>
          </Link>
          <span className="rounded-full bg-brand px-2 py-0.5 font-mono text-[10px] font-medium text-brand-foreground">
            v{__SUTRA_VERSION__}
          </span>
        </div>
        <SidebarMenu>
          <SidebarMenuItem>
            <SidebarMenuButton
              onClick={onSearch}
              aria-label="Search"
              tooltip="Search (⌘K)"
              className={cn(item, 'bg-sidebar-accent text-muted-foreground shadow-xs hover:text-foreground')}
            >
              <Search />
              <span className={hideCollapsed}>Search</span>
              <kbd className={cn('ml-auto rounded-full border px-1.5 font-mono text-[10px]', hideCollapsed)}>
                ⌘K
              </kbd>
            </SidebarMenuButton>
          </SidebarMenuItem>
        </SidebarMenu>
      </SidebarHeader>

      <SidebarContent className="group-data-[collapsible=icon]:items-center">
        {nav.map((group) => (
          <SidebarGroup key={group.label}>
            <SidebarGroupLabel className="label-mono">{group.label}</SidebarGroupLabel>
            <SidebarMenu className="gap-1.5">
              {group.items.map((it) => (
                <SidebarMenuItem key={it.to}>
                  <SidebarMenuButton
                    asChild
                    tooltip={it.title}
                    isActive={isActive(pathname, it.to)}
                    className={item}
                  >
                    <Link to={it.to}>
                      <it.icon />
                      <span>{it.title}</span>
                    </Link>
                  </SidebarMenuButton>
                </SidebarMenuItem>
              ))}
            </SidebarMenu>
          </SidebarGroup>
        ))}
      </SidebarContent>

      <SidebarFooter className="items-center gap-3 pb-3">
        <div
          role="status"
          className="w-full rounded-2xl bg-sidebar-accent p-2.5 shadow-xs group-data-[collapsible=icon]:w-auto group-data-[collapsible=icon]:p-2"
        >
          <div className="flex items-center gap-2 text-sm font-medium">
            <span title={conn.label} className={cn('size-2 shrink-0 rounded-full', conn.dot)} />
            <span className={hideCollapsed}>{conn.label}</span>
          </div>
          <div className={cn('mt-0.5 truncate font-mono text-[11px] text-muted-foreground', hideCollapsed)}>
            {location.host}
          </div>
        </div>
        <DropdownMenu>
          <DropdownMenuTrigger
            aria-label="Account"
            className="flex w-full cursor-pointer items-center gap-2.5 rounded-full p-1 text-left outline-none hover:bg-sidebar-accent focus-visible:ring-2 focus-visible:ring-ring group-data-[collapsible=icon]:w-auto"
          >
            <span className="grid size-9 shrink-0 place-items-center rounded-full bg-brand font-semibold text-brand-foreground uppercase">
              {name[0]}
            </span>
            <span className={cn('min-w-0 flex-1 leading-tight', hideCollapsed)}>
              <span className="block truncate text-sm font-medium">{name}</span>
              <span className="block truncate text-xs text-muted-foreground">
                {me?.email || 'Administrator'}
              </span>
            </span>
          </DropdownMenuTrigger>
          <DropdownMenuContent side={collapsed ? 'right' : 'top'} align="start" className="w-56">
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
        <Tooltip>
          <TooltipTrigger asChild>
            <button
              type="button"
              onClick={toggleSidebar}
              aria-label={collapsed ? 'Expand sidebar' : 'Collapse sidebar'}
              className="hidden size-10 cursor-pointer place-items-center rounded-full bg-primary text-primary-foreground outline-none hover:bg-primary/85 focus-visible:ring-2 focus-visible:ring-ring md:grid"
            >
              {collapsed ? <ArrowUpRight className="size-4" /> : <ArrowDownLeft className="size-4" />}
            </button>
          </TooltipTrigger>
          <TooltipContent side="right">{collapsed ? 'Expand' : 'Collapse'} (⌘B)</TooltipContent>
        </Tooltip>
      </SidebarFooter>
    </Sidebar>
  )
}
