#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
compose=(docker compose -f "${root}/deploy/compose/development.yml")

if (( $# > 1 )); then
    echo "Usage: $0 [--no-build]" >&2
    exit 2
fi

case "${1:-}" in
    "") build=(--build) ;;
    --no-build) build=() ;;
    *) echo "Usage: $0 [--no-build]" >&2; exit 2 ;;
esac

"${compose[@]}" up --wait "${build[@]}"
