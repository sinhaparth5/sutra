import { useEffect, useState } from 'react'

/** Re-renders every 30 s so relative times keep moving. */
export function useNow() {
  const [now, setNow] = useState(Date.now)
  useEffect(() => {
    const t = setInterval(() => setNow(Date.now()), 30_000)
    return () => clearInterval(t)
  }, [])
  return now
}
