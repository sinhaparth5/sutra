import type { Credential, CredentialTypeInfo } from './api'

export const MASK = '••••'

/** The Google services a `google` credential can ask for, by label. */
export const GOOGLE_SCOPES: Record<string, string> = {
  'Gmail: send': 'https://www.googleapis.com/auth/gmail.send',
  'Gmail: read': 'https://www.googleapis.com/auth/gmail.readonly',
  'Gmail: labels': 'https://www.googleapis.com/auth/gmail.modify',
  Sheets: 'https://www.googleapis.com/auth/spreadsheets',
  'Drive files': 'https://www.googleapis.com/auth/drive.file',
  'Calendar events': 'https://www.googleapis.com/auth/calendar.events',
}

/** oauth2 and google: has the provider handed over a token, and is it past expiresAt? */
export function oauthStatus(c: Pick<Credential, 'type' | 'data'>, now: number) {
  if (c.type !== 'oauth2' && c.type !== 'google') return undefined
  if (c.data.accessToken !== MASK) return 'not connected'
  const exp = Number(c.data.expiresAt)
  return exp && exp * 1000 < now ? 'expired' : 'connected'
}

/**
 * The PUT/POST `data` from the form. Secret inputs start empty and are never pre-filled, so on
 * an edit an empty secret is left out (the server keeps it); plain fields are always sent.
 */
export function payload(type: CredentialTypeInfo, values: Record<string, string>, editing: boolean) {
  const data: Record<string, string> = {}
  for (const f of type.fields) {
    const v = values[f.name] ?? ''
    if (!(f.secret && editing && v === '')) data[f.name] = v
  }
  return data
}

/** Form start values: plain fields from the credential, secret ones always blank. */
export const initial = (type: CredentialTypeInfo, c?: Pick<Credential, 'data'>) =>
  Object.fromEntries(type.fields.map((f) => [f.name, f.secret ? '' : (c?.data[f.name] ?? '')]))

/** A manifest's inline SVG as an <img> src: an image can't run script, unlike innerHTML. */
export const svgSrc = (svg: string) => `data:image/svg+xml;charset=utf-8,${encodeURIComponent(svg)}`
