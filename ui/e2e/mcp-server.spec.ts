import { expect, test } from '@playwright/test'

test('MCP server settings: read-only tools switch, create a token once, revoke it', async ({ page }) => {
  let cfg = { readTools: false, tokens: [] as { id: string; name: string; createdAt: string }[] }
  const puts: unknown[] = []
  await page.routeWebSocket(/\/api\/v1\/ws/, () => {})
  await page.route('**/api/v1/**', async (route) => {
    const req = route.request()
    const path = new URL(req.url()).pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    if (path === '/auth/me') return json({ name: 'admin', email: 'admin@example.com' })
    if (path === '/credentials') return json([])
    if (path === '/settings/email') return json({ credentialId: '', from: '', baseUrl: '' })
    if (path === '/settings/assistant') return json({ credentialId: '', model: '', baseUrl: '' })
    if (path === '/settings/alerts')
      return json({ enabled: false, email: '', chatType: 'slack', chatUrl: '', webhookUrl: '', throttleMinutes: 10, baseUrl: '' })
    if (path === '/settings/mcp' && req.method() === 'PUT') {
      puts.push(req.postDataJSON())
      cfg = { ...cfg, ...(req.postDataJSON() as { readTools: boolean }) }
      return json(cfg)
    }
    if (path === '/settings/mcp') return json(cfg)
    if (path === '/settings/mcp/tokens' && req.method() === 'POST') {
      const { name } = req.postDataJSON() as { name: string }
      cfg.tokens = [{ id: 't1', name, createdAt: '2026-12-19T10:00:00Z' }]
      return json({ id: 't1', name, token: 'sutra_secret123' }, 201)
    }
    if (path === '/settings/mcp/tokens/t1' && req.method() === 'DELETE') {
      cfg.tokens = []
      return route.fulfill({ status: 204 })
    }
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })

  await page.goto('/settings')
  const origin = new URL(page.url()).origin
  await expect(page.getByRole('textbox', { name: 'Endpoint' })).toHaveValue(`${origin}/mcp`)

  const toggle = page.getByRole('switch', { name: 'Read-only tools' })
  await expect(toggle).not.toBeChecked()
  await toggle.click()
  await expect(toggle).toBeChecked()
  expect(puts).toEqual([{ readTools: true }])

  await expect(page.getByRole('button', { name: 'Create token' })).toBeDisabled()
  await page.getByRole('textbox', { name: 'New token' }).fill('Claude Code')
  await page.getByRole('button', { name: 'Create token' }).click()
  await expect(page.getByRole('textbox', { name: 'New MCP token' })).toHaveValue('sutra_secret123')
  await expect(page.getByRole('textbox', { name: 'Claude Code command' })).toHaveValue(
    `claude mcp add --transport http sutra ${origin}/mcp --header "Authorization: Bearer sutra_secret123"`,
  )
  await expect(page.getByRole('list', { name: 'MCP tokens' })).toContainText('Claude Code')

  await page.getByRole('button', { name: 'Revoke Claude Code' }).click()
  await expect(page.getByRole('list', { name: 'MCP tokens' })).toHaveCount(0)

  // The secret is gone after a reload; the switch state came from the server.
  await page.reload()
  await expect(page.getByRole('textbox', { name: 'New MCP token' })).toHaveCount(0)
  await expect(page.getByRole('switch', { name: 'Read-only tools' })).toBeChecked()
})
