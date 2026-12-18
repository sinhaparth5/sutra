import { expect, test } from '@playwright/test'

const node = (id: string, name: string, type: string, x: number) => ({
  id,
  name,
  type,
  typeVersion: 1,
  parameters: type === 'code' ? { code: 'return items' } : {},
  position: { x, y: 0 },
  disabled: false,
  retryOnFail: false,
  maxTries: 3,
  timeoutMs: 0,
  onError: 'stop',
})
const types = [
  { type: 'manualTrigger', trigger: true, inputs: 0, outputs: ['main'], casePorts: false, parameters: {} },
  { type: 'code', trigger: false, inputs: 1, outputs: ['main'], casePorts: false, parameters: {} },
]

test('edit, save twice, restore v1 and the canvas matches v1', async ({ page }) => {
  type Def = { name: string; nodes: unknown[]; edges: unknown[] }
  const v1: Def = {
    name: 'History',
    nodes: [node('a', 'Start', 'manualTrigger', 0), node('b', 'Code', 'code', 300)],
    edges: [{ source: 'a', sourcePort: 'main', target: 'b', targetPort: 0 }],
  }
  const at = (v: number) => `2026-01-01T00:0${v}:00Z`
  const versions: { definition: Def; note: string | null }[] = [{ definition: v1, note: null }]
  const wf = () => ({
    id: 'w1',
    name: versions.at(-1)!.definition.name,
    active: false,
    version: versions.length,
    createdAt: at(1),
    updatedAt: at(versions.length),
    definition: { version: 1, ...versions.at(-1)!.definition },
  })
  const calls: string[] = []
  await page.routeWebSocket(/\/api\/v1\/ws/, () => {})
  await page.route('**/api/v1/**', async (route) => {
    const req = route.request()
    const path = new URL(req.url()).pathname.replace('/api/v1', '')
    const json = (body: unknown, status = 200) => route.fulfill({ status, json: body })
    if (req.method() === 'PUT' && path === '/workflows/w1') {
      calls.push('save')
      versions.push({ definition: (req.postDataJSON() as { definition: Def }).definition, note: null })
      return json(wf())
    }
    const restore = path.match(/^\/workflows\/w1\/versions\/(\d+)\/restore$/)
    if (restore) {
      calls.push(`restore ${restore[1]}`)
      versions.push({
        definition: versions[Number(restore[1]) - 1]!.definition,
        note: `restored from v${restore[1]}`,
      })
      return json(wf())
    }
    const one = path.match(/^\/workflows\/w1\/versions\/(\d+)$/)
    if (one) {
      const v = Number(one[1])
      return json({
        version: v,
        savedAt: at(v),
        note: versions[v - 1]!.note,
        definition: { version: 1, ...versions[v - 1]!.definition },
      })
    }
    if (path === '/workflows/w1/versions')
      return json({
        items: versions
          .map((x, i) => ({
            version: i + 1,
            savedAt: at(i + 1),
            note: x.note,
            nodeCount: x.definition.nodes.length,
          }))
          .reverse(),
      })
    if (path === '/workflows/w1') return json(wf())
    if (path === '/node-types') return json(types)
    return json({ error: { code: 'not_found', message: 'mock' } }, 404)
  })

  await page.goto('/workflows/w1')
  const nodes = page.locator('.react-flow__node')
  const save = page.getByRole('button', { name: /^Save/ })
  await expect(nodes).toHaveCount(2)

  // v2: Code deleted.
  await page.locator('.react-flow__node', { hasText: 'Code' }).click()
  await page.keyboard.press('Delete')
  await expect(nodes).toHaveCount(1)
  await save.click()
  await expect(save).toHaveText('Saved')
  // v3: a note added.
  await page.locator('.react-flow__pane').click({ position: { x: 5, y: 5 } })
  await page.keyboard.press('Shift+N')
  await expect(page.getByTestId('note')).toHaveCount(1)
  await save.click()
  await expect(save).toHaveText('Saved')
  expect(calls).toEqual(['save', 'save'])

  await page.getByRole('button', { name: 'Version history' }).click()
  const list = page.getByRole('list', { name: 'Versions' })
  await expect(list.getByRole('button')).toHaveCount(3)
  await expect(list.getByRole('button').first()).toContainText('current')
  await list.getByRole('button', { name: /^v1/ }).click()
  const preview = page.getByTestId('version-preview')
  await expect(preview.locator('.react-flow__node')).toHaveCount(2)
  await expect(page.getByText('Bring back')).toBeVisible()
  await page.getByRole('button', { name: 'Restore v1' }).click()

  await expect(page.getByText('Restored v1 as v4')).toBeVisible()
  expect(calls).toEqual(['save', 'save', 'restore 1'])
  await expect(nodes.filter({ hasText: 'Code' })).toHaveCount(1)
  await expect(nodes).toHaveCount(2) // Start and Code; the note is gone
  await expect(page.getByTestId('note')).toHaveCount(0)
  await expect(save).toHaveText('Saved')
  await expect(page.locator('.react-flow__edge')).toHaveCount(1)
})
