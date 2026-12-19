import type { QueryClient } from '@tanstack/react-query'
import { HeadContent, Outlet, createRootRouteWithContext, useRouterState } from '@tanstack/react-router'
import { lazy, Suspense, useState, type CSSProperties } from 'react'

import { AppSidebar } from '@/components/app-sidebar'
import { CommandMenu } from '@/components/command-menu'
import { TopBar } from '@/components/top-bar'
import { SidebarInset, SidebarProvider } from '@/components/ui/sidebar'
import { Toaster } from '@/components/ui/sonner'
import { TooltipProvider } from '@/components/ui/tooltip'
import { PUBLIC_PAGES } from '@/lib/api'

const Devtools = import.meta.env.DEV
  ? lazy(async () => {
      const [{ TanStackRouterDevtools }, { ReactQueryDevtools }] = await Promise.all([
        import('@tanstack/react-router-devtools'),
        import('@tanstack/react-query-devtools'),
      ])
      return {
        default: () => (
          <>
            <TanStackRouterDevtools position="bottom-right" />
            <ReactQueryDevtools buttonPosition="bottom-left" />
          </>
        ),
      }
    })
  : () => null

export const Route = createRootRouteWithContext<{ queryClient: QueryClient }>()({
  head: () => ({ meta: [{ title: 'sutra' }] }),
  component: RootLayout,
})

function RootLayout() {
  const [searchOpen, setSearchOpen] = useState(false)
  const bare = useRouterState({ select: (s) => PUBLIC_PAGES.includes(s.location.pathname) })
  if (bare)
    return (
      <>
        <HeadContent />
        <Outlet />
      </>
    )
  return (
    <TooltipProvider>
      <HeadContent />
      {/* Icon rail by default, as in designs/; shadcn writes sidebar_state when toggled. */}
      <SidebarProvider
        defaultOpen={document.cookie.includes('sidebar_state=true')}
        style={{ '--sidebar-width-icon': '3.5rem' } as CSSProperties}
      >
        <AppSidebar onSearch={() => setSearchOpen(true)} />
        <SidebarInset className="md:peer-data-[variant=inset]:rounded-[1.75rem] md:peer-data-[variant=inset]:shadow-none">
          <TopBar />
          <Outlet />
        </SidebarInset>
      </SidebarProvider>
      <CommandMenu open={searchOpen} onOpenChange={setSearchOpen} />
      <Toaster />
      <Suspense>
        <Devtools />
      </Suspense>
    </TooltipProvider>
  )
}
