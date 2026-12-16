import { expect, test } from '@playwright/test'

const row = (i: number, status = 'SUCCESS') => ({
  id: `0190aaaa-0000-7000-8000-${String(i).padStart(12, '0')}`,
  workflowId: 'w1',
  mode: 'cron',
  status,
  startedAt: '2026-01-01T00:00:00Z',
  finishedAt: '2026-01-01T00:00:01.500Z',
  error: null,
  retryOf: null,
})
const wf = {
  id: 'w1',
  name: 'Nightly',
  active: true,
  version: 1,
  createdAt: '2026-01-01T00:00:00Z',
  updatedAt: '2026-01-01T00:00:00Z',
  triggers: ['scheduleTrigger'],
  nodeCount: 2,
  lastExecution: null,
}

test('filters go to the server, pages load on scroll, bulk actions hit each row', async ({ page }) => {
  await page.routeWebSocket(/\/api\/v1\/ws/, () => {})
  const lists: string[] = []
  const calls: string[] = []
  await page.route('**/api/v1/**', async (route) => {
    const req = route.request()
    const url = new URL(req.url())
    const path = url.pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    if (req.method() !== 'GET') {
      calls.push(`${req.method()} ${path}`)
      return path.endsWith('/retry') ? json({ executionId: 'n' }, 202) : route.fulfill({ status: 204 })
    }
    if (path === '/workflows') return json({ items: [wf], nextCursor: null })
    if (path === '/executions') {
      const q = url.searchParams
      lists.push(q.toString())
      if (q.get('status') === 'FAILED') return json({ items: [row(900, 'FAILED')], nextCursor: null })
      // 60 rows over two pages: the second only loads once the table is scrolled down.
      const first = !q.get('cursor')
      const items = Array.from({ length: first ? 50 : 10 }, (_, i) => row(first ? i : 50 + i))
      return json({ items, nextCursor: first ? 'c1' : null })
    }
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })

  await page.goto('/executions')
  const rows = page.locator('tbody tr').filter({ has: page.getByRole('checkbox') })
  await expect(rows).toHaveCount(50)
  await expect(rows.first()).toContainText('Nightly')
  await expect(rows.first()).toContainText('1.5 s')
  await expect(rows.first().getByRole('link')).toHaveText('00000000') // id tail
  await page.getByText('Loading more…').scrollIntoViewIfNeeded()
  await expect(rows).toHaveCount(60)
  expect(lists.at(-1)).toBe('cursor=c1')

  // Status chip, mode and dates all filter server-side and live in the URL.
  await page.getByRole('group', { name: 'Status' }).getByRole('button', { name: 'failed' }).click()
  await expect(rows).toHaveCount(1)
  await page.getByLabel('Mode').selectOption('cron')
  await page.getByLabel('From').fill('2026-01-01')
  await expect(page).toHaveURL(/status=FAILED/)
  await expect(page).toHaveURL(/mode=cron/)
  await expect(page).toHaveURL(/from=2026-01-01/)
  const last = new URLSearchParams(lists.at(-1))
  expect([last.get('status'), last.get('mode'), !!last.get('from')]).toEqual(['FAILED', 'cron', true])

  await page.getByRole('checkbox', { name: 'Select all' }).check()
  await page.getByRole('button', { name: 'Retry failed (1)' }).click()
  await expect.poll(() => calls).toEqual([`POST /executions/${row(900).id}/retry`])
  await page.getByRole('checkbox', { name: 'Select all' }).check()
  await page.getByRole('button', { name: 'Delete' }).click()
  await expect.poll(() => calls.at(-1)).toBe(`DELETE /executions/${row(900).id}`)
})
