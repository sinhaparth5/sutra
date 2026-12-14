import type { InfiniteData, QueryClient } from '@tanstack/react-query'
import { useSyncExternalStore } from 'react'

import { apiToken, type ExecutionDetail, type ExecutionPage, type ExecutionStatus } from './api'
import { keys } from './queries'

type NodeStatus = ExecutionDetail['nodes'][number]['status']
type Base = { serverTime: string; executionId: string; workflowId: string }

/** Server → client frames, see docs/api/websocket.md. */
export type Frame =
  | (Base & { type: 'EXECUTION_STARTED'; mode: string })
  | (Base & { type: 'NODE_RUNNING'; nodeId: string })
  | (Base & {
      type: 'NODE_COMPLETED' | 'NODE_FAILED'
      nodeId: string
      status: NodeStatus
      durationMs: number
      itemCount: Record<string, number>
      error: string
    })
  | (Base & { type: 'EXECUTION_FINISHED'; status: ExecutionStatus; error: string })
  | { type: 'HEARTBEAT' | 'RESYNC' | 'ACK'; serverTime?: string }
  | { type: 'ERROR'; message: string }

export type Connection = 'connecting' | 'live' | 'offline'

let connection: Connection = 'connecting'
const listeners = new Set<() => void>()
const setConnection = (c: Connection) => {
  if (c === connection) return
  connection = c
  for (const l of listeners) l()
}
const subscribe = (l: () => void) => (listeners.add(l), () => void listeners.delete(l))

/** The socket's state, for the top-bar pill. */
export const useTelemetry = () => useSyncExternalStore(subscribe, () => connection)

const resync = (qc: QueryClient) =>
  qc.invalidateQueries({ queryKey: ['executions'] }, { cancelRefetch: false })

/** Folds one frame into the Query cache. Exported for telemetry.check.ts. */
export function applyFrame(qc: QueryClient, f: Frame) {
  switch (f.type) {
    case 'EXECUTION_STARTED':
      // ponytail: refetch lists on every start; patch them in place if runs/s ever makes this chatty.
      void qc.invalidateQueries({ queryKey: ['executions', 'list'] }, { cancelRefetch: false })
      return
    case 'NODE_RUNNING':
      qc.setQueryData<ExecutionDetail>(keys.execution(f.executionId), (e) => e && { ...e, status: 'RUNNING' })
      return
    case 'NODE_COMPLETED':
    case 'NODE_FAILED': {
      const run = {
        nodeId: f.nodeId,
        status: f.status,
        startedAt: new Date(Date.parse(f.serverTime) - f.durationMs).toISOString(),
        durationMs: f.durationMs,
        itemCount: Object.values(f.itemCount).reduce((a, b) => a + b, 0),
        error: f.error || null,
      }
      qc.setQueryData<ExecutionDetail>(
        keys.execution(f.executionId),
        (e) => e && { ...e, nodes: [...e.nodes.filter((n) => n.nodeId !== f.nodeId), run] },
      )
      return
    }
    case 'EXECUTION_FINISHED': {
      const patch = { status: f.status, error: f.error || null, finishedAt: f.serverTime }
      qc.setQueryData<ExecutionDetail>(keys.execution(f.executionId), (e) => e && { ...e, ...patch })
      qc.setQueriesData<InfiniteData<ExecutionPage>>(
        { queryKey: ['executions', 'list'] },
        (d) =>
          d && {
            ...d,
            pages: d.pages.map((p) => ({
              ...p,
              items: p.items.map((x) => (x.id === f.executionId ? { ...x, ...patch } : x)),
            })),
          },
      )
      return
    }
    case 'RESYNC':
      void resync(qc)
      return
  }
}

export const backoff = (attempt: number) => Math.min(30_000, 500 * 2 ** attempt) * (0.5 + Math.random() / 2)

/** Opens /api/v1/ws for the app's lifetime, reconnecting with backoff. Returns a stop function. */
export function startTelemetry(qc: QueryClient) {
  let ws: WebSocket | undefined
  let attempt = 0
  let stopped = false
  let retry: ReturnType<typeof setTimeout> | undefined
  let watchdog: ReturnType<typeof setTimeout> | undefined
  // Heartbeats come every 20 s; silence for 45 s means a dead link the browser hasn't noticed.
  const arm = () => {
    clearTimeout(watchdog)
    watchdog = setTimeout(() => ws?.close(), 45_000)
  }

  const connect = () => {
    const token = apiToken()
    const proto = location.protocol === 'https:' ? 'wss' : 'ws'
    ws = new WebSocket(
      `${proto}://${location.host}/api/v1/ws${token ? `?token=${encodeURIComponent(token)}` : ''}`,
    )
    ws.onopen = () => {
      ws?.send(JSON.stringify({ type: 'subscribe', workflowId: '*' }))
      attempt = 0
      arm()
      setConnection('live')
      void resync(qc) // frames were missed while the socket was down
    }
    ws.onmessage = (e) => {
      arm()
      applyFrame(qc, JSON.parse(String(e.data)) as Frame)
    }
    ws.onclose = () => {
      clearTimeout(watchdog)
      if (stopped) return
      setConnection('offline')
      retry = setTimeout(connect, backoff(attempt++))
    }
  }

  connect()
  return () => {
    stopped = true
    clearTimeout(retry)
    clearTimeout(watchdog)
    ws?.close()
  }
}
