#!/bin/sh
# Usage: changelog.sh <tag>. Markdown release notes from conventional commit subjects since the
# previous v* tag (or the first commit). Features, fixes and perf get sections; the rest is "Other".
set -eu
tag=$1
prev=$(git describe --tags --abbrev=0 --match 'v*' "$tag^" 2>/dev/null || true)
git log --format='%s (%h)' ${prev:+"$prev.."}"$tag" | sed 's/^ *//' | awk '
  /^feat(\(|!|:)/ { f[++nf] = $0; next }
  /^fix(\(|!|:)/  { x[++nx] = $0; next }
  /^perf(\(|!|:)/ { p[++np] = $0; next }
  { o[++no] = $0 }
  function out(title, a, n,   i) { if (n) { print "## " title "\n"; for (i = 1; i <= n; i++) print "- " a[i]; print "" } }
  END { out("Features", f, nf); out("Fixes", x, nx); out("Performance", p, np); out("Other", o, no) }'
