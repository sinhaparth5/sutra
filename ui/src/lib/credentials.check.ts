// Run: pnpm dlx --allow-build=esbuild tsx src/lib/credentials.check.ts
import { initial, MASK, oauthStatus, payload } from './credentials'

const eq = (a: unknown, b: unknown) => {
  if (JSON.stringify(a) !== JSON.stringify(b))
    throw new Error(`credentials check failed: ${JSON.stringify(a)} != ${JSON.stringify(b)}`)
}

const jira = {
  type: 'jiraApiToken' as const,
  fields: [
    { name: 'email', secret: false },
    { name: 'token', secret: true },
  ],
}
// Secrets are never pre-filled; an untouched one is left out of an edit, sent on create.
eq(initial(jira, { data: { email: 'a@b', token: MASK } }), { email: 'a@b', token: '' })
eq(payload(jira, { email: 'a@b', token: '' }, true), { email: 'a@b' })
eq(payload(jira, { email: 'a@b', token: '' }, false), { email: 'a@b', token: '' })
eq(payload(jira, { email: 'a@b', token: 'new' }, true), { email: 'a@b', token: 'new' })

const now = 2_000_000_000_000
eq(oauthStatus({ type: 'bearerToken', data: {} }, now), undefined)
eq(oauthStatus({ type: 'oauth2', data: { accessToken: '' } }, now), 'not connected')
eq(oauthStatus({ type: 'oauth2', data: { accessToken: MASK, expiresAt: '1' } }, now), 'expired')
eq(oauthStatus({ type: 'oauth2', data: { accessToken: MASK, expiresAt: '' } }, now), 'connected')
console.log('credentials ok')
