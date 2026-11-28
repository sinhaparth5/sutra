import { createFileRoute } from '@tanstack/react-router'
import { Monitor, Moon, Sun } from 'lucide-react'
import { useTheme } from 'next-themes'

import { Page } from '@/components/page'
import { ToggleGroup, ToggleGroupItem } from '@/components/ui/toggle-group'

export const Route = createFileRoute('/settings')({
  head: () => ({ meta: [{ title: 'Settings · sutra' }] }),
  component: SettingsPage,
})

function SettingsPage() {
  const { theme, setTheme } = useTheme()
  return (
    <Page title="Settings" description="Instance preferences.">
      <section className="flex items-center justify-between rounded-xl border bg-card p-4">
        <div>
          <div className="text-sm font-medium">Theme</div>
          <div className="text-sm text-muted-foreground">Light matches the default design.</div>
        </div>
        <ToggleGroup type="single" variant="outline" value={theme} onValueChange={(v) => v && setTheme(v)}>
          <ToggleGroupItem value="light" aria-label="Light">
            <Sun />
          </ToggleGroupItem>
          <ToggleGroupItem value="dark" aria-label="Dark">
            <Moon />
          </ToggleGroupItem>
          <ToggleGroupItem value="system" aria-label="System">
            <Monitor />
          </ToggleGroupItem>
        </ToggleGroup>
      </section>
    </Page>
  )
}
