#!/bin/sh
# Usage: check-release.sh <sutra binary>. Fails unless the only dynamic deps are glibc's and the
# binary is under 20 MiB; prints a markdown line for the CI job summary.
set -eu
bin=$1 max=20971520
extra=$(ldd "$bin" | grep -vE 'linux-vdso|ld-linux|lib(c|m|pthread|dl)\.so' || true)
[ -z "$extra" ] || { echo "non-glibc dynamic deps:"; echo "$extra"; exit 1; } >&2
size=$(stat -c %s "$bin")
echo "release binary: **$size bytes** ($((size / 1048576)) MiB, limit 20 MiB)"
[ "$size" -le "$max" ] || { echo "release binary over 20 MiB" >&2; exit 1; }
