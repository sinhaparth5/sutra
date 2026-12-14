import { createFileRoute } from '@tanstack/react-router'

import { Page } from '@/components/page'
import { schedulesQuery } from '@/lib/queries'

export const Route = createFileRoute('/schedules')({
  loader: ({ context }) => context.queryClient.ensureQueryData(schedulesQuery()),
  head: () => ({ meta: [{ title: 'Schedules · sutra' }] }),
  component: () => <Page title="Schedules" description="Past and upcoming cron runs on a timeline." />,
})
