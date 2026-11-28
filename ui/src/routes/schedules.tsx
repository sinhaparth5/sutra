import { createFileRoute } from '@tanstack/react-router'

import { Page } from '@/components/page'

export const Route = createFileRoute('/schedules')({
  component: () => <Page title="Schedules" description="Past and upcoming cron runs on a timeline." />,
})
