import { expect, test, type Page } from '@playwright/test'

// The engine's dataTable entry from GET /api/v1/node-types.
const dataTableType = {
  "casePorts": false,
  "category": "Database",
  "displayName": "Data Table",
  "inputs": 1,
  "outputs": [
    "main",
    "true",
    "false"
  ],
  "parameters": {
    "properties": {
      "filterColumn": {
        "format": "dataTableColumn",
        "type": "string"
      },
      "filterValue": {},
      "limit": {
        "minimum": 1,
        "type": "integer"
      },
      "operation": {
        "enum": [
          "insert",
          "upsert",
          "get",
          "update",
          "delete",
          "exists"
        ]
      },
      "table": {
        "format": "dataTable",
        "type": "string"
      },
      "values": {
        "type": "object"
      }
    },
    "required": [
      "table"
    ],
    "type": "object"
  },
  "source": "builtin",
  "trigger": false,
  "type": "dataTable"
}

type Row = { id: number; createdAt: string; updatedAt: string } & Record<string, unknown>
type Table = { id: string; name: string; columns: { name: string; type: string; unique?: boolean }[] }

/** An in-memory /data-tables backend plus one workflow holding a dataTable node. */
async function mock(page: Page) {
  const tables: Table[] = []
  const rows: Record<string, Row[]> = {}
  let nextRow = 1
  const at = '2026-01-01T00:00:00Z'
  const out = (t: Table) => ({
    ...t,
    rowCount: rows[t.id]!.length,
    bytes: 0,
    createdAt: at,
    updatedAt: at,
  })
  const wf = {
    id: 'w1',
    name: 'Dedupe',
    active: false,
    version: 1,
    createdAt: at,
    updatedAt: at,
    definition: {
      version: 1,
      name: 'Dedupe',
      nodes: [{ id: 'n1', name: 'Data table', type: 'dataTable', parameters: {}, position: { x: 0, y: 0 } }],
      edges: [],
    },
  }
  await page.routeWebSocket(/\/api\/v1\/ws/, () => {})
  await page.route('**/api/v1/**', async (route) => {
    const req = route.request()
    const path = new URL(req.url()).pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    const m = path.match(/^\/data-tables(?:\/([^/]+))?(?:\/rows(?:\/(\d+))?)?$/)
    if (m) {
      const t = tables.find((x) => x.id === m[1] || x.name === m[1])
      const body = req.postDataJSON() as Record<string, unknown> | null
      if (!m[1] && req.method() === 'POST') {
        const nt = { id: `t${tables.length + 1}`, ...(body as Omit<Table, 'id'>) }
        tables.push(nt)
        rows[nt.id] = []
        return json(out(nt), 201)
      }
      if (!m[1]) return json({ items: tables.map(out) })
      if (!t) return json({ error: { code: 'not_found', message: 'no table' } }, 404)
      if (!path.includes('/rows')) return json(out(t))
      if (req.method() === 'POST') {
        const added = (body!.rows as Record<string, unknown>[]).map((v) => ({
          id: nextRow++,
          createdAt: at,
          updatedAt: at,
          ...v,
        }))
        rows[t.id]!.push(...added)
        return json({ items: added }, 201)
      }
      if (req.method() === 'PATCH') {
        const r = rows[t.id]!.find((x) => x.id === Number(m[2]))!
        Object.assign(r, body!.values)
        return json(r)
      }
      return json({ items: rows[t.id], nextCursor: null })
    }
    if (path === '/workflows/w1') return json(wf)
    if (path === '/workflows/w1/pins') return json({})
    if (path === '/node-types') return json([dataTableType])
    if (path === '/executions') return json({ items: [], nextCursor: null })
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })
  return { rows }
}

test('create a table, add and edit a row, pick it in the Data Table node', async ({ page }) => {
  const { rows } = await mock(page)
  await page.goto('/tables')
  await page.getByRole('button', { name: 'New table' }).first().click()
  const d = page.getByRole('dialog')
  await d.getByLabel('Table name').fill('seen')
  await d.getByLabel('Column 1 name').fill('guid')
  await d.getByRole('switch', { name: 'Column 1 unique' }).click()
  await d.getByRole('button', { name: 'Create' }).click()

  await expect(page).toHaveURL(/\/tables\/t1$/)
  await expect(page.getByRole('heading', { name: 'seen' })).toBeVisible()
  await page.getByRole('button', { name: 'Add row' }).click()
  const cell = page.getByLabel('guid value')
  await cell.fill('abc')
  await cell.press('Enter')
  await expect.poll(() => rows.t1?.[0]?.guid).toBe('abc')

  await page.goto('/workflows/w1')
  await page.locator('.react-flow__node').first().dblclick()
  const inspector = page.getByRole('dialog')
  const table = inspector.getByLabel('Table', { exact: true })
  await expect(table.locator('option', { hasText: 'seen' })).toHaveCount(1)
  await table.selectOption({ label: 'seen' })
  await expect(inspector.getByLabel('Filter column', { exact: true }).locator('option', { hasText: 'guid' })).toHaveCount(1)
})
