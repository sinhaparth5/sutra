import { Link, useRouterState } from '@tanstack/react-router'
import { CircleHelp, LogOut, Search } from 'lucide-react'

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

export function AppSidebar({ onSearch }: { onSearch: () => void }) {
  const pathname = useRouterState({ select: (s) => s.location.pathname })

  return (
    <Sidebar variant="inset">
      <SidebarHeader className="gap-3">
        <div className="flex items-center gap-2.5 rounded-lg border bg-card p-2 shadow-xs">
          <div className="grid size-8 place-items-center rounded-md bg-primary font-mono text-sm font-semibold text-primary-foreground">
            S
          </div>
          <div className="min-w-0 leading-tight">
            <div className="text-sm font-semibold">sutra</div>
            <div className="truncate font-mono text-[11px] text-muted-foreground">./sutra-data</div>
          </div>
        </div>
        <button
          type="button"
          onClick={onSearch}
          className="flex h-9 items-center gap-2 rounded-lg border bg-card px-2.5 text-sm text-muted-foreground shadow-xs outline-none hover:text-foreground focus-visible:ring-2 focus-visible:ring-ring"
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
                    className="data-[active=true]:border data-[active=true]:shadow-xs"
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

      <SidebarFooter>
        <SidebarMenu>
          <SidebarMenuItem>
            <SidebarMenuButton asChild>
              <a href="https://github.com/sinhaparth5/sutra" target="_blank" rel="noreferrer">
                <CircleHelp />
                <span>Help and docs</span>
              </a>
            </SidebarMenuButton>
          </SidebarMenuItem>
          <SidebarMenuItem>
            <SidebarMenuButton onClick={() => void api.logout().finally(() => location.assign('/login'))}>
              <LogOut />
              <span>Log out</span>
            </SidebarMenuButton>
          </SidebarMenuItem>
        </SidebarMenu>
        <div className="rounded-lg border bg-card p-2.5 shadow-xs">
          <div className="text-sm font-medium">Local instance</div>
          <div className="font-mono text-[11px] text-muted-foreground">127.0.0.1:8080</div>
        </div>
      </SidebarFooter>
    </Sidebar>
  )
}
