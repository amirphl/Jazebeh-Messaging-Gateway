#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
if [[ "${1:-}" == "--dry-run" ]]; then
    echo "DRY-RUN: remove all local Compose containers and PostgreSQL/Kafka/Redis volumes"
    exit 0
fi
if [[ $# -ne 0 ]]; then
    echo "Usage: $0 [--dry-run]" >&2
    exit 2
fi

docker compose -f "${root}/deploy/compose/development.yml" down --volumes --remove-orphans
