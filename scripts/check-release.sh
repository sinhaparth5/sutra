#!/bin/sh
# Usage: check-release.sh <sutra binary>. Fails unless the only dynamic deps are glibc's and the
# binary is under 24 MiB; prints a markdown line for the CI job summary.
set -eu
bin=$1 max=25165824
extra=$(ldd "$bin" | grep -vE 'linux-vdso|ld-linux|lib(c|m|pthread|dl)\.so' || true)
[ -z "$extra" ] || { echo "non-glibc dynamic deps:"; echo "$extra"; exit 1; } >&2
size=$(stat -c %s "$bin")
echo "release binary: **$size bytes** ($((size / 1048576)) MiB, limit 24 MiB)"
[ "$size" -le "$max" ] || { echo "release binary over 24 MiB" >&2; exit 1; }
