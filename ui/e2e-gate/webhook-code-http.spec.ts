import { execFileSync } from 'node:child_process'

import { expect, test } from '@playwright/test'

// Phase 4 exit: build Webhook → Code → HTTP Request in the real UI against the real engine, activate
// it, fire the production webhook with curl, then watch the live overlay and read the output pane.
test('build, activate and trigger Webhook → Code → HTTP Request', async ({ page, baseURL }) => {
  await page.goto('/workflows') // no session yet: sent to the login page, then back
  await expect(page).toHaveURL(/\/login\?next=/)
  await page.getByLabel('Username or email').fill('admin')
  await page.getByLabel('Password', { exact: true }).fill('gate-test-password')
  await page.getByRole('button', { name: 'Log in' }).click()
  await expect(page).toHaveURL(/\/workflows$/)
  await page.getByRole('button', { name: 'New workflow' }).first().click() // top bar; the empty state has one too
  await expect(page).toHaveURL(/\/workflows\/[\w-]+$/)
  const id = new URL(page.url()).pathname.split('/').pop()!

  // The palette stays open; each pick chains from the selected node, which is the one just added.
  await page.getByRole('button', { name: 'Add first node' }).click()
  for (const name of ['Webhook', 'Code', 'HTTP request']) {
    await page.getByPlaceholder('Search nodes…').fill(name)
    await page.getByRole('option', { name: new RegExp(`^${name}`) }).click()
  }
  const node = (name: string) => page.locator('.react-flow__node', { hasText: name })
  await expect(page.locator('.react-flow__node')).toHaveCount(3)
  await expect(page.locator('.react-flow__edge')).toHaveCount(2)
  await page.getByRole('button', { name: 'Add node' }).click() // closes the palette

  const inspect = async (name: string) => {
    await node(name).first().dblclick()
    await expect(page.getByRole('dialog')).toBeVisible()
  }
  await inspect('Code')
  const code = page.getByRole('dialog').locator('.monaco-editor').first()
  await code.click()
  await page.keyboard.press('ControlOrMeta+A')
  await page.keyboard.insertText("return items.map((i) => ({ greeting: 'hello ' + i.json.body.name }))")
  await page.keyboard.press('Escape')
  await page.keyboard.press('Escape')
  await expect(page.getByRole('dialog')).toHaveCount(0)

  await inspect('HTTP request')
  await page
    .getByRole('dialog')
    .getByRole('textbox', { name: /^Url/ })
    .fill('http://127.0.0.1:5298/echo?greeting={{ encodeURIComponent($json.greeting) }}')
  await page.keyboard.press('Escape')
  await expect(page.getByRole('dialog')).toHaveCount(0)

  await page.getByRole('button', { name: 'Save', exact: true }).click()
  await expect(page.getByRole('button', { name: 'Saved' })).toBeVisible()

  await page.goto('/workflows')
  // This run's card: the innermost element holding both its link and a switch (other runs of
  // the suite may share the server, all named "Untitled workflow").
  const toggle = page
    .locator('div')
    .filter({ has: page.locator(`a[href="/workflows/${id}"]`) })
    .filter({ has: page.getByRole('switch') })
    .last()
    .getByRole('switch')
  await toggle.click()
  await expect(toggle).toBeChecked()
  await page.goto(`/workflows/${id}`)
  await expect(page.locator('.react-flow__node')).toHaveCount(3)

  const out = execFileSync('curl', [
    '-sS',
    '--fail-with-body',
    '-X',
    'POST',
    '-H',
    'content-type: application/json',
    '-d',
    '{"name":"Ada"}',
    `${baseURL}/webhook/${id}/hook`,
  ]).toString()
  expect(out).toBeTruthy()

  for (const name of ['Webhook', 'Code', 'HTTP request'])
    await expect(node(name).locator('[data-run]')).toHaveAttribute('data-run', 'SUCCESS')
  await expect(page.getByText('1 item', { exact: true }).first()).toBeVisible()

  await inspect('HTTP request')
  const output = page.getByRole('dialog').getByLabel('Output data', { exact: true })
  await expect(output).toContainText('echoed')
  await expect(output).toContainText('hello Ada')
})
