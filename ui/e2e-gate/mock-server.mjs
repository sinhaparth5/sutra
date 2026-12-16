// The HTTP Request node's target: echoes the request back as JSON.
import { createServer } from 'node:http'

createServer((req, res) => {
  let body = ''
  req.on('data', (c) => (body += c))
  req.on('end', () => {
    const url = new URL(req.url, 'http://mock')
    res.setHeader('content-type', 'application/json')
    res.end(
      JSON.stringify({
        echoed: true,
        method: req.method,
        path: url.pathname,
        query: Object.fromEntries(url.searchParams),
        body,
      }),
    )
  })
}).listen(5298, '127.0.0.1')
