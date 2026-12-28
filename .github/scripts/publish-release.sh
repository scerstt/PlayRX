#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 3 ]]; then
  echo "usage: $0 <version> <tag> <asset> [asset ...]" >&2
  exit 2
fi

version=$1
tag=$2
shift 2

repo=${GITHUB_REPOSITORY:?}
target=${GITHUB_SHA:?}

for _ in {1..5}; do
  if gh release view "$tag" --repo "$repo" >/dev/null 2>&1; then
    break
  fi
  if gh release create "$tag" --repo "$repo" --target "$target" --title "Play RX $version" --generate-notes; then
    break
  fi
  sleep 3
done

gh release view "$tag" --repo "$repo" >/dev/null
gh release upload "$tag" "$@" --repo "$repo" --clobber
