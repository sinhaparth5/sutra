import { expect, test } from '@playwright/test'

const days = Array.from({ length: 30 }, (_, i) => ({
  date: `2026-11-${String(i + 1).padStart(2, '0')}`,
  succeeded: 10 + i,
  failed: i % 5,
  canceled: i % 7 === 0 ? 1 : 0,
}))
const stats = {
  since: '2026-11-29T12:00:00.000Z',
  activeWorkflows: 3,
  executions: 42,
  succeeded: 40,
  failed: 2,
  days,
  p50Ms: 850,
  p95Ms: 4200,
  failing: [
    {
      workflowId: 'w1',
      name: 'Invoice sync',
      failed: 7,
      lastExecutionId: 'e9',
      lastFailedAt: '2026-11-30T09:00:00.000Z',
    },
  ],
}

test('the home dashboard shows tiles, runs per day and failing workflows', async ({ page }) => {
  await page.routeWebSocket(/\/api\/v1\/ws/, () => {})
  await page.route('**/api/v1/**', async (route) => {
    const path = new URL(route.request().url()).pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    if (path === '/stats') return json(stats)
    if (path === '/executions' || path === '/workflows' || path === '/schedules')
      return json({ items: [], nextCursor: null })
    if (path === '/credentials') return json([])
    if (path === '/auth/me') return json({ name: 'admin', email: 'admin@example.com' })
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })

  await page.goto('/')
  await expect(page.getByText('4.2 s')).toBeVisible()
  await expect(page.getByText('p95 duration (24 h), median 850 ms')).toBeVisible()

  const bars = page.getByTestId('day-bar')
  await expect(bars).toHaveCount(7)
  await expect(bars.last()).toHaveAttribute('title', '2026-11-30: 43 runs, 39 succeeded, 4 failed, 0 canceled')
  await page.getByRole('radio', { name: '30 days' }).click()
  await expect(bars).toHaveCount(30)

  await page.getByRole('link', { name: /Invoice sync.*7 failed/ }).click()
  await expect(page).toHaveURL(/\/executions\/e9$/)
})
