# docker build --build-arg SUTRA_GIT_SHA=$(git rev-parse --short HEAD) -t sutra .
# docker run -p 8080:8080 -v sutra:/data sutra

# UI is arch-independent: build it once on the build host.
FROM --platform=$BUILDPLATFORM node:lts-slim AS ui
RUN npm install -g corepack && corepack enable
WORKDIR /ui
COPY ui/package.json ui/pnpm-lock.yaml ui/pnpm-workspace.yaml ./
RUN pnpm install --frozen-lockfile
COPY ui/ ./
RUN pnpm build

# bookworm = glibc 2.36, the same glibc as the distroless runtime below.
FROM gcc:14-bookworm AS engine
RUN apt-get update && apt-get install -y --no-install-recommends \
      ninja-build zip unzip curl git pkg-config linux-libc-dev python3-pip bison flex \
 && pip install --break-system-packages cmake==3.31.6 \
 && rm -rf /var/lib/apt/lists/*
# arm64 has no prebuilt vcpkg tools; use the system cmake/ninja everywhere.
ENV VCPKG_ROOT=/vcpkg VCPKG_FORCE_SYSTEM_BINARIES=1
WORKDIR /src
COPY vcpkg.json ./
RUN git clone https://github.com/microsoft/vcpkg.git /vcpkg \
 && git -C /vcpkg checkout "$(python3 -c 'import json; print(json.load(open("vcpkg.json"))["builtin-baseline"])')" \
 && /vcpkg/bootstrap-vcpkg.sh -disableMetrics
COPY . .
COPY --from=ui /ui/dist ui/dist
ARG SUTRA_GIT_SHA=unknown
# Configure runs vcpkg, which downloads every dependency's source; one DNS blip on a CI runner
# fails the whole (45 min under QEMU) build. Retry it: ports already built come back from the
# binary cache in seconds. A fresh build dir drops the half-configured CMake cache.
RUN --mount=type=cache,target=/root/.cache/vcpkg \
    for i in 1 2 3; do \
      cmake --preset release -DSUTRA_SKIP_UI=ON -DSUTRA_GIT_SHA=$SUTRA_GIT_SHA && break; \
      [ "$i" = 3 ] && exit 1; \
      echo "configure failed (attempt $i), retrying in 30s"; rm -rf build/release; sleep 30; \
    done \
 && cmake --build --preset release --target sutra \
 && sh scripts/check-release.sh build/release/sutra \
 && mkdir /data

# distroless/cc ships glibc, libgcc and tzdata (/usr/share/zoneinfo, for cron timezones).
FROM gcr.io/distroless/cc-debian12:nonroot
COPY --from=engine /src/build/release/sutra /sutra
# Owned by nonroot so a fresh named volume mounted here is writable.
COPY --from=engine --chown=nonroot:nonroot /data /data
ENV SUTRA_DISABLE_EXECUTE_COMMAND=1
USER nonroot
VOLUME /data
EXPOSE 8080
ENTRYPOINT ["/sutra", "serve", "--host", "0.0.0.0", "--data", "/data"]
