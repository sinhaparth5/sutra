// 0 (under 8 characters) to 4: length plus character variety. A hint for the setup page only; the
// engine enforces just the 8-character minimum.
// ponytail: a heuristic, not zxcvbn; add a dictionary check if weak picks become a problem.
export function strength(pw: string): 0 | 1 | 2 | 3 | 4 {
  if (pw.length < 8) return 0
  const kinds = [/[a-z]/, /[A-Z]/, /\d/, /[^A-Za-z0-9]/].filter((r) => r.test(pw)).length
  const score = 1 + (pw.length >= 12 ? 1 : 0) + (pw.length >= 16 ? 1 : 0) + (kinds >= 3 ? 1 : 0)
  return Math.min(4, score) as 0 | 1 | 2 | 3 | 4
}
