import { expect, test, type Page } from '@playwright/test'

const node = (id: string, name: string, type: string, x: number, y = 0) => ({
  id,
  name,
  type,
  typeVersion: 1,
  parameters: type === 'if' ? { combine: 'and', conditions: [] } : {},
  position: { x, y },
  disabled: false,
  retryOnFail: false,
  maxTries: 3,
  timeoutMs: 0,
  onError: 'stop',
})
const types = [
  { type: 'manualTrigger', trigger: true, inputs: 0, outputs: ['main'], casePorts: false, parameters: {} },
  { type: 'if', trigger: false, inputs: 1, outputs: ['true', 'false'], casePorts: false, parameters: {} },
  { type: 'code', trigger: false, inputs: 1, outputs: ['main'], casePorts: false, parameters: {} },
]

/** Mocks the engine for one workflow (Start → If → Code, stacked on one spot) and records writes. */
async function open(page: Page) {
  const wf = {
    id: 'w1',
    name: 'Keys',
    active: false,
    version: 1,
    createdAt: '2026-01-01T00:00:00Z',
    updatedAt: '2026-01-01T00:00:00Z',
    definition: {
      version: 1,
      name: 'Keys',
      nodes: [
        node('a', 'Start', 'manualTrigger', 0),
        node('b', 'If', 'if', 0, 0),
        node('c', 'Code', 'code', 0, 0),
      ],
      edges: [
        { source: 'a', sourcePort: 'main', target: 'b', targetPort: 0 },
        { source: 'b', sourcePort: 'true', target: 'c', targetPort: 0 },
      ],
    },
  }
  const calls: string[] = []
  await page.routeWebSocket(/\/api\/v1\/ws/, () => {})
  await page.route('**/api/v1/**', async (route) => {
    const req = route.request()
    const path = new URL(req.url()).pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    if (req.method() === 'PUT' && path === '/workflows/w1') {
      calls.push('save')
      const { definition } = req.postDataJSON() as { definition: typeof wf.definition }
      Object.assign(wf, { definition, name: definition.name, version: wf.version + 1 })
      return json(wf)
    }
    if (req.method() === 'POST' && path === '/workflows/w1/run') {
      calls.push('run')
      return json({ executionId: 'e1' }, 202)
    }
    if (path === '/workflows/w1') return json(wf)
    if (path === '/node-types') return json(types)
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })
  await page.goto('/workflows/w1')
  await expect(page.locator('.react-flow__node')).toHaveCount(3)
  return {
    wf,
    calls,
    nodes: page.locator('.react-flow__node'),
    save: page.getByRole('button', { name: /^Save/ }),
  }
}

/** Shift+L, then wait for the fitView animation to stop so clicks land on nodes. */
async function arrange(page: Page) {
  await page.keyboard.press('Shift+L')
  let last: string | null = ''
  await expect
    .poll(
      async () => {
        const now = await page.locator('.react-flow__viewport').getAttribute('style')
        const still = now === last
        last = now
        return still
      },
      { intervals: [150] },
    )
    .toBe(true)
}

const select = (page: Page, name: string) =>
  page.locator('.react-flow__node', { hasText: name }).first().click({ force: true })

test('Shift+L lays out left to right and Ctrl+S saves', async ({ page }) => {
  const { wf, calls, save } = await open(page)
  await arrange(page)
  await expect(save).toHaveText('Save')
  await page.keyboard.press('Control+s')
  await expect(save).toHaveText('Saved')
  expect(calls).toEqual(['save'])
  const x = Object.fromEntries(wf.definition.nodes.map((n) => [n.name, n.position.x]))
  expect(x.Start).toBeLessThan(x.If!)
  expect(x.If).toBeLessThan(x.Code!)
})

test('Ctrl+Enter saves pending edits, then runs', async ({ page }) => {
  const { calls } = await open(page)
  await page.keyboard.press('Control+Enter')
  await expect(page.getByText('Test run started')).toBeVisible()
  expect(calls).toEqual(['run'])
  await arrange(page)
  await page.keyboard.press('Control+Enter')
  await expect.poll(() => calls).toEqual(['run', 'save', 'run'])
})

test('Delete and Backspace remove the selection; Ctrl+Z / Ctrl+Shift+Z undo and redo', async ({ page }) => {
  const { nodes } = await open(page)
  await arrange(page)
  await select(page, 'Code')
  await page.keyboard.press('Delete')
  await expect(nodes).toHaveCount(2)
  await select(page, 'If')
  await page.keyboard.press('Backspace')
  await expect(nodes).toHaveCount(1)
  await page.keyboard.press('Control+z')
  await expect(nodes).toHaveCount(2)
  await page.keyboard.press('Control+z')
  await expect(nodes).toHaveCount(3)
  await expect(page.locator('.react-flow__edge')).toHaveCount(2)
  await page.keyboard.press('Control+Shift+z')
  await expect(nodes).toHaveCount(2)
})

test('Ctrl+C / Ctrl+V duplicates the selection with fresh names', async ({ page, context }) => {
  await context.grantPermissions(['clipboard-read', 'clipboard-write'])
  const { nodes } = await open(page)
  await arrange(page)
  await select(page, 'If')
  await page.keyboard.press('Control+c')
  await page.keyboard.press('Control+v')
  await expect(nodes).toHaveCount(4)
  await expect(page.locator('.react-flow__node', { hasText: 'If 2' })).toBeVisible()
})

test('D toggles disabled, Tab opens the palette, ? opens the cheat sheet', async ({ page }) => {
  const { wf, save } = await open(page)
  await arrange(page)
  await select(page, 'Code')
  await page.keyboard.press('d')
  await page.keyboard.press('Control+s')
  await expect(save).toHaveText('Saved')
  expect(wf.definition.nodes.find((n) => n.name === 'Code')!.disabled).toBe(true)

  await page.locator('.react-flow__pane').click()
  await page.keyboard.press('Tab')
  await expect(page.getByPlaceholder('Search nodes…')).toBeFocused()
  await page.getByRole('button', { name: 'Close' }).click()

  await page.locator('.react-flow__pane').click()
  await page.keyboard.press('?')
  await expect(page.getByRole('dialog', { name: 'Keyboard shortcuts' })).toBeVisible()
})

test('right-click menus: duplicate and delete a node, delete an edge, add a node at the pane', async ({
  page,
}) => {
  const { nodes } = await open(page)
  await arrange(page)
  const edges = page.locator('.react-flow__edge')
  const item = (name: string | RegExp) => page.getByRole('menuitem', { name })

  await page.locator('.react-flow__node', { hasText: 'Code' }).click({ button: 'right' })
  await item('Duplicate').click()
  await expect(nodes).toHaveCount(4)
  await page.locator('.react-flow__node', { hasText: 'Code 2' }).click({ button: 'right' })
  await item(/^Delete/).click()
  await expect(nodes).toHaveCount(3)

  await page.locator('.react-flow__node', { hasText: 'If' }).click({ button: 'right' })
  await item('Open').click()
  await expect(page.getByRole('dialog')).toBeVisible()
  await page.keyboard.press('Escape')

  await expect(edges).toHaveCount(2)
  await edges.first().locator('.react-flow__edge-interaction').click({ button: 'right', force: true })
  await item('Delete connection').click()
  await expect(edges).toHaveCount(1)

  const pane = await page.locator('.react-flow__pane').boundingBox()
  await page.mouse.click(pane!.x + pane!.width - 80, pane!.y + pane!.height - 200, { button: 'right' })
  await item('Add node here').click()
  await page.getByPlaceholder('Search nodes…').fill('code')
  await page.keyboard.press('Enter')
  await expect(nodes).toHaveCount(4)
})

test('shortcuts stay quiet while typing in a field', async ({ page }) => {
  const { calls, nodes, save } = await open(page)
  await arrange(page)
  await page.keyboard.press('Control+s')
  await expect(save).toHaveText('Saved')
  await select(page, 'Code')
  await page.locator('.react-flow__pane').click()
  await page.keyboard.press('Tab')
  const search = page.getByPlaceholder('Search nodes…')
  await expect(search).toBeFocused()
  await search.fill('zz') // matches no node, so the field's own Enter picks nothing
  await search.press('d')
  await search.press('Shift+L')
  await search.press('Backspace')
  await search.press('Control+s')
  await search.press('Control+Enter')
  await search.press('Control+z')
  await search.press('Tab')
  await expect(save).toHaveText('Saved')
  await expect(nodes).toHaveCount(3)
  expect(calls).toEqual(['save'])
})

test('the top bar title renames the workflow; Escape and an empty name keep the old one', async ({
  page,
}) => {
  const { wf, save } = await open(page)
  const title = page.getByRole('textbox', { name: 'Workflow name' })
  await title.fill('Nope')
  await title.press('Escape')
  await title.fill('  ')
  await title.press('Enter')
  await expect(title).toHaveValue('Keys')
  await expect(save).toHaveText('Saved')
  await title.fill('Daily report')
  await title.press('Enter')
  await expect(save).toHaveText('Save')
  await page.keyboard.press('Control+s')
  await expect(save).toHaveText('Saved')
  expect(wf.definition.name).toBe('Daily report')
  expect(wf.name).toBe('Daily report')
  await page.keyboard.press('Control+z')
  await expect(title).toHaveValue('Keys')
})

test('leaving with unsaved edits asks in our own dialog', async ({ page }) => {
  const { calls } = await open(page)
  await arrange(page)
  const nav = page.getByRole('link', { name: 'Executions' }).first()
  const dialog = page.getByRole('dialog', { name: 'Unsaved changes' })
  await nav.click()
  await dialog.getByRole('button', { name: 'Stay' }).click()
  await expect(dialog).toBeHidden()
  await expect(page).toHaveURL(/\/workflows\/w1$/)
  await nav.click()
  await dialog.getByRole('button', { name: 'Save and leave' }).click()
  await expect(page).toHaveURL(/\/executions/)
  expect(calls).toEqual(['save'])
})
