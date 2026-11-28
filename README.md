# sutra

Single-binary workflow & cron automation engine: C++23 core, SQLite WAL, sandboxed QuickJS, embedded React editor.

Design: [docs/design/sutra.md](docs/design/sutra.md) · Roadmap: [Sutra project](https://github.com/users/sinhaparth5/projects/10)

## Build

Requires GCC 14+ or Clang 18+, CMake 3.28+, Ninja, Node 24 + pnpm, and [vcpkg](https://github.com/microsoft/vcpkg) with `VCPKG_ROOT` set.

```sh
cmake --preset dev            # first run builds C++ deps via vcpkg (slow once)
cmake --build --preset dev    # builds the UI (pnpm) and embeds it into the binary
ctest --preset dev
./build/dev/sutra serve       # http://127.0.0.1:8080
```

Engine-only loop: `cmake --preset dev -DSUTRA_SKIP_UI=ON`. UI dev server: `pnpm -C ui dev` (proxies `/api` and `/webhook*` to :8080).
