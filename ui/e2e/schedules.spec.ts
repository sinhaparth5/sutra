import { expect, test, type WebSocketRoute } from '@playwright/test'

test.use({ timezoneId: 'UTC', locale: 'en-US' })

const run = (
  id: string,
  startedAt: string,
  finishedAt: string | null,
  status: string,
  error: string | null = null,
) => ({
  id,
  workflowId: 'w1',
  mode: 'cron',
  status,
  startedAt,
  finishedAt,
  error,
  retryOf: null,
})
const hourly = (fired: boolean) => ({
  workflowId: 'w1',
  name: 'Hourly sync',
  triggers: [{ id: 't', cron: '0 * * * *', interval: null, timezone: 'Europe/Berlin' }],
  runs: [
    run('e1', '2026-03-08T09:00:01Z', '2026-03-08T09:02:00Z', 'SUCCESS'),
    run('e2', '2026-03-08T10:00:01Z', '2026-03-08T10:00:03Z', 'FAILED', 'HTTP 502 from api'),
    ...(fired ? [run('e3', '2026-03-08T11:00:00Z', null, 'RUNNING')] : []),
  ],
  missed: [{ at: '2026-03-08T08:00:00Z', triggerId: 't' }],
  upcoming: ['11', '12'].map((h) => ({ at: `2026-03-08T${h}:00:00.000Z`, triggerId: 't' })),
})
const daily = {
  workflowId: 'w2',
  name: 'Daily report',
  triggers: [{ id: 't', cron: null, interval: 86400, timezone: 'UTC' }],
  runs: [],
  missed: [],
  upcoming: [],
}

test('timeline: grid, now-line, popover, live projection → run, day/week navigation', async ({ page }) => {
  await page.clock.setFixedTime(new Date('2026-03-08T10:30:00Z'))
  let ws: WebSocketRoute | undefined
  await page.routeWebSocket(/\/api\/v1\/ws/, (r) => void (ws = r))
  const windows: string[] = []
  let fired = false
  await page.route('**/api/v1/**', async (route) => {
    const url = new URL(route.request().url())
    const path = url.pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    if (path === '/schedules') {
      windows.push(`${url.searchParams.get('from')} ${url.searchParams.get('to')}`)
      return json({ from: '', to: '', items: [daily, hourly(fired)] })
    }
    if (path === '/executions/e2')
      return json({
        ...run('e2', '2026-03-08T10:00:01Z', '2026-03-08T10:00:03Z', 'FAILED'),
        nodes: [
          {
            nodeId: 't',
            status: 'SUCCESS',
            startedAt: '2026-03-08T10:00:01Z',
            durationMs: 1,
            itemCount: 1,
            error: null,
          },
          {
            nodeId: 'h',
            status: 'FAILED',
            startedAt: '2026-03-08T10:00:02Z',
            durationMs: 900,
            itemCount: 3,
            error: null,
          },
        ],
      })
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })

  await page.goto('/schedules')
  await expect.poll(() => windows[0]).toBe('2026-03-08T00:00:00.000Z 2026-03-09T00:00:00.000Z')
  await expect(page.getByText('Sunday, Mar 8 · 2 runs · 2 active schedules')).toBeVisible()
  for (const s of ['queued', 'running', 'success', 'failed', 'missed'])
    await expect(page.getByRole('list', { name: 'Legend' })).toContainText(s)
  await expect(page.getByTestId('now-line')).toHaveText('10:30 AM')
  await expect(page.getByText('0 * * * * · Europe/Berlin')).toBeVisible()
  await expect(page.getByText('every 86400s · UTC')).toBeVisible()
  await expect(page.getByText('1 run failed in the last hour')).toBeVisible()

  await expect(page.getByRole('button', { name: 'Hourly sync missed 8:00 AM' })).toBeVisible()
  await expect(page.getByRole('button', { name: 'Hourly sync upcoming 11:00 AM' })).toBeVisible()
  await page.getByRole('button', { name: 'Hourly sync failed 10:00 AM' }).click()
  const card = page.getByRole('dialog')
  await expect(card).toContainText('HTTP 502 from api')
  await expect(card).toContainText('Items out3')
  await expect(card.getByRole('link', { name: 'Open execution' })).toHaveAttribute('href', '/executions/e2')
  await page.keyboard.press('Escape')

  // The 11:00 cron fires: the projection turns into a running block.
  fired = true
  await expect.poll(() => !!ws).toBe(true)
  ws!.send(
    JSON.stringify({
      type: 'EXECUTION_STARTED',
      mode: 'cron',
      serverTime: '2026-03-08T11:00:00Z',
      executionId: 'e3',
      workflowId: 'w1',
    }),
  )
  await expect(page.getByRole('button', { name: 'Hourly sync running 11:00 AM' })).toBeVisible()
  await expect(page.getByRole('button', { name: 'Hourly sync upcoming 11:00 AM' })).toHaveCount(0)

  await page.getByLabel('Workflow').selectOption('w1')
  await expect(page.getByText('Showing 1 of 2 schedules')).toBeVisible()
  await page.getByRole('button', { name: 'Next' }).click()
  await expect(page).toHaveURL(/day=2026-03-09/)
  await page.getByRole('radio', { name: 'Week' }).click()
  await expect.poll(() => windows.at(-1)).toBe('2026-03-09T00:00:00.000Z 2026-03-16T00:00:00.000Z')
  await page.getByRole('button', { name: 'Today' }).click()
  await expect(page).not.toHaveURL(/day=/)
})
