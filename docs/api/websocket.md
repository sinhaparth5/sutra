# Live telemetry: `GET /api/v1/ws`

A WebSocket that streams execution progress, so the editor never polls. With auth on, the browser's session cookie authenticates it (the upgrade must carry the page's own `Origin`); scripts send `Authorization: Bearer <token>` or `?token=<token>`.

## Client → server

```json
{"type": "subscribe", "workflowId": "<id>"}
{"type": "subscribe", "executionId": "<id>"}
{"type": "subscribe", "workflowId": "*"}
{"type": "unsubscribe", "workflowId": "<id>"}
```

Each message gets `{"type": "ACK"}` or `{"type": "ERROR", "message": "..."}`. `*` (as either id) means every execution.

## Server → client

Every frame has `type` and `serverTime` (ISO 8601, ms, UTC). Execution frames also have `executionId` and `workflowId`, and node frames have `nodeId`.

| `type` | Extra fields |
|---|---|
| `EXECUTION_STARTED` | `mode` |
| `NODE_RUNNING` | — |
| `NODE_COMPLETED` | `status` (`SUCCESS`, `SKIPPED`, `CANCELED`), `durationMs`, `itemCount` `{port: n}`, `error` |
| `NODE_FAILED` | `status`, `durationMs`, `itemCount`, `error` (first 500 bytes) |
| `EXECUTION_FINISHED` | `status`, `error` |
| `HEARTBEAT` | — (on connect, then every 20 s) |
| `RESYNC` | — |

Frames never carry items or logs: fetch them from `GET /api/v1/executions/{id}/nodes/{nodeId}`.

A client that reads too slowly has frames dropped once 256 are waiting. A `RESYNC` frame follows when it catches up: refetch the execution over REST. A client that doesn't answer pings is closed after 40 s.
