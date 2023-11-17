#!/usr/bin/env bash
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
docker compose -f "${root}/deploy/compose/development.yml" up --detach \
    postgres kafka kafka-init redis mock-candoo otel-collector
