import { expect, test } from '@playwright/test'

// The engine's mcp entry from GET /api/v1/node-types.
const mcpType = {
  casePorts: false,
  category: 'AI',
  displayName: 'MCP Client',
  inputs: 1,
  outputs: ['main'],
  parameters: {
    properties: {
      arguments: { format: 'mcpArguments', type: 'object' },
      credential: { credentialType: 'mcpServer', type: 'string' },
      operation: { enum: ['callTool', 'listTools'] },
      tool: { format: 'mcpTool', type: 'string' },
    },
    required: ['credential'],
    type: 'object',
  },
  source: 'builtin',
  trigger: false,
  type: 'mcp',
}

test('the MCP node picks a tool from the server and fills its arguments as a form', async ({ page }) => {
  const at = '2026-01-01T00:00:00Z'
  const asked: string[] = []
  let saved: unknown
  await page.routeWebSocket(/\/api\/v1\/ws/, () => {})
  await page.route('**/api/v1/**', async (route) => {
    const req = route.request()
    const path = new URL(req.url()).pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    if (path === '/node-types') return json([mcpType])
    if (path === '/credentials')
      return json([
        { id: 'c1', name: 'Docs server', type: 'mcpServer', data: {}, createdAt: at, updatedAt: at },
      ])
    if (path === '/credentials/c1/mcp-tools') {
      asked.push(path)
      return json({
        tools: [
          {
            name: 'search',
            description: 'Searches the docs.',
            inputSchema: {
              type: 'object',
              properties: { query: { type: 'string' }, limit: { type: 'integer' } },
              required: ['query'],
            },
          },
          { name: 'ping', inputSchema: { type: 'object' } },
        ],
      })
    }
    if (path === '/workflows/w1' && req.method() === 'PUT') {
      saved = req.postDataJSON()
      return json({ ...(saved as object), id: 'w1', active: false, version: 2, createdAt: at, updatedAt: at })
    }
    if (path === '/workflows/w1')
      return json({
        id: 'w1',
        name: 'Docs',
        active: false,
        version: 1,
        createdAt: at,
        updatedAt: at,
        definition: {
          version: 1,
          name: 'Docs',
          nodes: [
            {
              id: 'n1',
              name: 'MCP',
              type: 'mcp',
              parameters: { credential: 'c1' },
              position: { x: 0, y: 0 },
            },
          ],
          edges: [],
        },
      })
    if (path === '/workflows/w1/pins') return json({})
    if (path === '/executions') return json({ items: [], nextCursor: null })
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })

  await page.goto('/workflows/w1')
  await page.locator('.react-flow__node').first().dblclick()
  const inspector = page.getByRole('dialog')
  const tool = inspector.getByLabel('Tool', { exact: true })
  await expect(tool.locator('option', { hasText: 'search' })).toHaveCount(1)
  await tool.selectOption('search')
  await expect(inspector.getByText('Searches the docs.')).toBeVisible()
  await inspector.getByLabel('Query', { exact: true }).fill('install')
  await inspector.getByLabel('Limit', { exact: true }).fill('3')
  // A tool without fields keeps the plain key/value editor.
  await tool.selectOption('ping')
  await expect(inspector.getByLabel('Query', { exact: true })).toHaveCount(0)
  await tool.selectOption('search')
  await expect(inspector.getByLabel('Query', { exact: true })).toHaveValue('install')
  expect(asked).toHaveLength(1) // one request, cached

  await page.keyboard.press('Escape')
  await page.keyboard.press('Control+s')
  await expect.poll(() => saved).toBeTruthy()
  const node = (saved as { definition: { nodes: { parameters: unknown }[] } }).definition.nodes[0]!
  expect(node.parameters).toEqual({
    credential: 'c1',
    tool: 'search',
    arguments: { query: 'install', limit: 3 },
  })
})
