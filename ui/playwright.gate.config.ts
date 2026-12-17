import { defineConfig } from '@playwright/test'

// Phase 4 gate: the real engine binary (UI embedded) on a fresh data dir, plus a mock HTTP target.
// SUTRA_BIN defaults to the dev build; rebuild it after UI changes, the bundle is embedded.
const bin = process.env.SUTRA_BIN ?? '../build/dev/sutra'

export default defineConfig({
  testDir: 'e2e-gate',
  use: {
    baseURL: 'http://127.0.0.1:5299',
    browserName: 'chromium',
    video: 'retain-on-failure',
    trace: 'retain-on-failure',
  },
  webServer: [
    {
      // The account exists from the start (no /setup); the spec logs in through the login page.
      command: `sh -c 'exec "${bin}" serve --port 5299 --data "$(mktemp -d)"'`,
      env: { SUTRA_ADMIN_PASSWORD: 'gate-test-password' },
      url: 'http://127.0.0.1:5299/healthz',
      reuseExistingServer: false,
      stdout: 'pipe',
    },
    { command: 'node e2e-gate/mock-server.mjs', port: 5298, reuseExistingServer: false },
  ],
})
