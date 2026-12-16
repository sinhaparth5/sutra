# sutra

Single-binary workflow & cron automation engine: C++23 core, SQLite WAL, sandboxed QuickJS, embedded React editor.

Design: [docs/design/sutra.md](docs/design/sutra.md) · Roadmap: [Sutra project](https://github.com/users/sinhaparth5/projects/10)

## Build

Requires GCC 14+ or Clang 19+, CMake 3.28+, Ninja, Node 24 + pnpm, and [vcpkg](https://github.com/microsoft/vcpkg) with `VCPKG_ROOT` set.

```sh
cmake --preset dev            # first run builds C++ deps via vcpkg (slow once)
cmake --build --preset dev    # builds the UI (pnpm) and embeds it into the binary
ctest --preset dev
./build/dev/sutra serve       # http://127.0.0.1:8080
./build/dev/sutra run examples/hello.json   # run a workflow once; see sutra --help
```

Engine-only loop: `cmake --preset dev -DSUTRA_SKIP_UI=ON`. UI dev server: `pnpm -C ui dev` (proxies `/api` and `/webhook*` to :8080).

## Deploy

Docker: `docker run -p 8080:8080 -v sutra:/data ghcr.io/sinhaparth5/sutra`.

Kubernetes: `kubectl apply -k deploy/k8s` (StatefulSet, 1 Gi PVC at `/data`, Service, ingress-nginx Ingress; set the host in `ingress.yaml`). Optional encryption key: `deploy/k8s/secret.example.yaml`.

The StatefulSet is `replicas: 1` and must stay that way: all state lives in one SQLite database with a single writer, and a second replica would either fail to mount the RWO volume or corrupt the database. See the scaling ceiling in [design doc §7](docs/design/sutra.md#7-weakest-point).

## Benchmarks

sutra vs n8n on the same machine, same CPU/memory limits and the same workflow: [benchmarks/RESULTS.md](benchmarks/RESULTS.md). Reproduce with `make -C benchmarks all` (needs Docker Compose and [hey](https://github.com/rakyll/hey)).
