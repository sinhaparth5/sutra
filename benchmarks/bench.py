#!/usr/bin/env python3
"""sutra vs n8n on the same machine and the same limits (docker-compose.yml).

Per system, RUNS times: cold start (container process start -> first 200 from the
readiness endpoint), idle RSS (10 s after ready), webhook throughput and p50/p99 for
N POSTs at C concurrent after a warm-up. Plus image size. Prints RESULTS.md to stdout,
progress to stderr. Needs: docker compose, hey (go install github.com/rakyll/hey@latest).
"""
import datetime, json, os, re, statistics, subprocess as sp, sys, time, urllib.request

RUNS, N, C, WARMUP = 5, 10000, 50, 500
PAYLOAD = '{"user": "ada", "qty": 3, "price": 50}'
HERE = os.path.dirname(os.path.abspath(__file__))
N8N_IMAGE = "n8nio/n8n:2.50.14"  # keep in step with docker-compose.yml
SYSTEMS = {
    "sutra": {"port": 18080, "ready": "/readyz", "image": "sutra:bench"},
    "n8n": {"port": 15678, "ready": "/healthz/readiness", "image": N8N_IMAGE, "hook": "/webhook/bench"},
}


def log(*a):
    print(*a, file=sys.stderr, flush=True)


def sh(*cmd):
    return sp.run(cmd, check=True, capture_output=True, text=True, cwd=HERE).stdout.strip()


def dc(*args):
    return sh("docker", "compose", *args)


TOKEN = ""  # sutra API token, set in setup()


def http(url, body=None):
    headers = {"content-type": "application/json"}
    if TOKEN:
        headers["authorization"] = f"Bearer {TOKEN}"
    req = urllib.request.Request(url, data=body and body.encode(), headers=headers)
    with urllib.request.urlopen(req, timeout=5) as r:
        return json.loads(r.read() or "null")


def wait_ready(base, path, timeout=120):
    end = time.time() + timeout
    while time.time() < end:
        try:
            urllib.request.urlopen(base + path, timeout=1).close()
            return time.time()
        except OSError:
            time.sleep(0.001)
    raise SystemExit(f"{base}{path} not ready after {timeout}s")


def started_at(cid):
    # docker gives nanoseconds; fromisoformat takes at most microseconds.
    s = sh("docker", "inspect", "-f", "{{.State.StartedAt}}", cid)
    s = re.sub(r"(\.\d{6})\d*", r"\1", s).replace("Z", "+00:00")
    return datetime.datetime.fromisoformat(s).timestamp()


def setup():
    global TOKEN
    log("setup: build sutra, pull n8n, load the workflow into each")
    dc("down", "-v")
    dc("build", "sutra")
    dc("pull", "n8n")
    s = SYSTEMS["sutra"]
    base = f"http://127.0.0.1:{s['port']}"
    dc("up", "-d", "sutra")
    wait_ready(base, s["ready"])
    TOKEN = dc("run", "--rm", "--entrypoint", "/sutra", "sutra", "token", "create", "--data", "/data")
    wf = json.load(open(os.path.join(HERE, "workflow-sutra.json")))
    wid = http(base + "/api/v1/workflows", json.dumps({"definition": wf}))["id"]
    http(base + f"/api/v1/workflows/{wid}/activate", "{}")
    s["hook"] = f"/webhook/{wid}/bench"
    dc("stop", "sutra")
    # n8n 2.x: import leaves the workflow unpublished; publish applies at the next start.
    dc("run", "--rm", "n8n", "import:workflow", "--input=/bench/workflow-n8n.json")
    dc("run", "--rm", "n8n", "publish:workflow", "--id=benchWorkflow0001")


def hey(url, n, c):
    out = sh("hey", "-n", str(n), "-c", str(c), "-m", "POST", "-T", "application/json", "-d", PAYLOAD, url)
    ok = sum(int(x) for x in re.findall(r"\[200\]\s+(\d+) responses", out))
    if ok != n:
        raise SystemExit(f"{url}: only {ok}/{n} replies were 200\n{out}")
    # hey@latest prints "50%% in", older builds "50% in".
    pct = lambda p: float(re.search(rf"{p}%+ in ([\d.]+) secs", out).group(1)) * 1000
    return float(re.search(r"Requests/sec:\s+([\d.]+)", out).group(1)), pct(50), pct(99)


def mib(s):  # "12.3MiB / 1GiB" -> 12.3
    v, unit = re.match(r"([\d.]+)\s*([KMG]i?B)", s).groups()
    return float(v) * {"KiB": 1 / 1024, "MiB": 1, "GiB": 1024}[unit]


def run(name):
    s = SYSTEMS[name]
    base = f"http://127.0.0.1:{s['port']}"
    dc("up", "-d", name)
    ready = wait_ready(base, s["ready"])
    cid = dc("ps", "-q", name)
    cold = (ready - started_at(cid)) * 1000
    time.sleep(10)
    rss = mib(sh("docker", "stats", "--no-stream", "--format", "{{.MemUsage}}", cid))
    hey(base + s["hook"], WARMUP, 10)
    rps, p50, p99 = hey(base + s["hook"], N, C)
    dc("stop", name)
    log(f"{name}: cold {cold:.1f} ms, idle {rss:.1f} MiB, {rps:.0f} req/s, p50 {p50:.2f} ms, p99 {p99:.2f} ms")
    return {"cold": cold, "rss": rss, "rps": rps, "p50": p50, "p99": p99}


def cell(xs):
    return f"{statistics.median(xs):,.1f} ({min(xs):,.1f}–{max(xs):,.1f})"


def main():
    setup()
    res = {name: [] for name in SYSTEMS}
    for i in range(RUNS):  # interleaved, so drift on the host hits both alike
        for name in SYSTEMS:
            log(f"run {i + 1}/{RUNS}")
            res[name].append(run(name))
    dc("down")
    size = {n: int(sh("docker", "image", "inspect", "-f", "{{.Size}}", s["image"])) / 2**20 for n, s in SYSTEMS.items()}
    ver = {
        "sutra": sh("docker", "run", "--rm", "--entrypoint", "/sutra", "sutra:bench", "--version"),
        "n8n": dc("run", "--rm", "n8n", "--version").splitlines()[-1],
    }
    cpu = next(l.split(":", 1)[1].strip() for l in open("/proc/cpuinfo") if l.startswith("model name"))
    mem = int(next(l.split()[1] for l in open("/proc/meminfo") if l.startswith("MemTotal"))) / 2**20
    col = lambda k: {n: [r[k] for r in res[n]] for n in SYSTEMS}
    rows = [("Cold start to ready (ms)", "cold"), ("Idle memory (MiB)", "rss"),
            ("Webhook throughput (req/s)", "rps"), ("Webhook p50 (ms)", "p50"), ("Webhook p99 (ms)", "p99")]
    med = lambda k, n: statistics.median(col(k)[n])
    print(f"""# Benchmarks: sutra vs n8n

Generated by `make -C benchmarks all` on {datetime.date.today()}. Median of {RUNS} runs, (min–max) in brackets.

| | sutra | n8n |
|---|---|---|
""" + "".join(f"| {label} | {cell(col(k)['sutra'])} | {cell(col(k)['n8n'])} |\n" for label, k in rows)
          + f"| Image size (MiB, uncompressed) | {size['sutra']:,.1f} | {size['n8n']:,.1f} |\n" + f"""
```mermaid
xychart-beta
  title "Webhook throughput, req/s (higher is better)"
  x-axis [sutra, n8n]
  bar [{med('rps', 'sutra'):.0f}, {med('rps', 'n8n'):.0f}]
```

```mermaid
xychart-beta
  title "Idle memory, MiB (lower is better)"
  x-axis [sutra, n8n]
  bar [{med('rss', 'sutra'):.1f}, {med('rss', 'n8n'):.1f}]
```

## Setup

- Machine: {cpu}, {os.cpu_count()} threads, {mem:.1f} GiB RAM, {sh('docker', 'version', '-f', 'Docker {{.Server.Version}} on {{.Server.Os}}/{{.Server.Arch}}')}.
- Versions: {ver['sutra']}; n8n {ver['n8n']} (`{N8N_IMAGE}`).
- Each container: 2 CPUs, 1 GiB memory. One system runs at a time, runs interleaved.
- Workflow, identical in both: Webhook → Set fields (`total = qty * price`) → If `total > 100` → Respond to Webhook
  ([sutra](workflow-sutra.json), [n8n](workflow-n8n.json)). Payload `{PAYLOAD}`.
- Load: `hey`, {WARMUP} warm-up requests, then {N:,} POSTs at {C} concurrent, from the host. Every reply must be 200.

## Fairness notes

- Both persist to SQLite and keep every execution with their default settings. n8n runs in regular mode (queue mode off).
- Cold start is measured from the container's process start (`docker inspect .State.StartedAt`) to the first 200 from
  `/readyz` (sutra) or `/healthz/readiness` (n8n), polled every millisecond, so container runtime overhead is excluded.
  Each run restarts the container with its data volume kept, so the workflow is already loaded and published.
- Idle memory is `docker stats` (cgroup usage without page cache) 10 s after ready, before any load.
- Image size is the uncompressed size from `docker image inspect`.
""")


if __name__ == "__main__":
    main()
