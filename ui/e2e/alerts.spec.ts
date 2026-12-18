import { expect, test } from '@playwright/test'

test('alert settings round-trip and the test alert toast', async ({ page }) => {
  let alerts = {
    enabled: false,
    email: '',
    chatType: 'slack',
    chatUrl: '',
    webhookUrl: '',
    throttleMinutes: 10,
    baseUrl: '',
  }
  const puts: unknown[] = []
  await page.routeWebSocket(/\/api\/v1\/ws/, () => {})
  await page.route('**/api/v1/**', async (route) => {
    const req = route.request()
    const path = new URL(req.url()).pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    if (path === '/auth/me') return json({ name: 'admin', email: 'admin@example.com' })
    if (path === '/credentials') return json([])
    if (path === '/settings/email') return json({ credentialId: '', from: '', baseUrl: '' })
    if (path === '/settings/alerts' && req.method() === 'PUT') {
      alerts = req.postDataJSON() as typeof alerts
      puts.push(alerts)
      return json(alerts)
    }
    if (path === '/settings/alerts') return json(alerts)
    if (path === '/settings/alerts/test') return json({ ok: true, message: 'test alert sent' })
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })

  await page.goto('/settings')
  await page.getByRole('switch', { name: 'Send failure alerts' }).click()
  await page.getByLabel('Chat', { exact: true }).selectOption('discord')
  await page.getByLabel('Incoming webhook URL').fill('https://discord.com/api/webhooks/1/x')
  await page.getByLabel('Minutes between alerts per workflow').fill('30')
  await expect(page.getByRole('button', { name: 'Send test alert' })).toHaveCount(0)
  await page.getByRole('button', { name: 'Save alerts' }).click()
  await expect(page.getByText('Alert settings saved')).toBeVisible()
  expect(puts).toHaveLength(1)
  expect(puts[0]).toMatchObject({
    enabled: true,
    chatType: 'discord',
    chatUrl: 'https://discord.com/api/webhooks/1/x',
    throttleMinutes: 30,
    baseUrl: new URL(page.url()).origin,
  })

  await page.reload()
  await expect(page.getByLabel('Incoming webhook URL')).toHaveValue('https://discord.com/api/webhooks/1/x')
  await expect(page.getByRole('switch', { name: 'Send failure alerts' })).toBeChecked()
  await page.getByRole('button', { name: 'Send test alert' }).click()
  await expect(page.getByText('Test alert sent', { exact: true })).toBeVisible()
})
