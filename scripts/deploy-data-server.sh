#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "${root}/scripts/lib/operations.sh"
inventory=""
dry=()
while (($#)); do
    case "$1" in
        --inventory) [[ $# -ge 2 ]] || exit 2; inventory="$2"; shift ;;
        --dry-run) dry=(--dry-run) ;;
        *) echo "Usage: $0 --inventory PATH [--dry-run]" >&2; exit 2 ;;
    esac
    shift
done
[[ -n "${inventory}" && -f "${inventory}" ]] || { echo "A readable inventory is required" >&2; exit 2; }
operation_init "deploy-data-server" "${dry[@]}"
require_commands docker
require_environment JAZEBEH_SECRETS_DIR JAZEBEH_BACKUP_DIR DATA_BIND_ADDRESS KAFKA_ADVERTISED_HOST KAFKA_SERVER_JAAS
run_operation test -d "${JAZEBEH_SECRETS_DIR}"
run_operation test -d "${JAZEBEH_BACKUP_DIR}"
run_operation docker compose -f "${root}/deploy/compose/data-production.yml" config --quiet
run_operation docker compose -f "${root}/deploy/compose/data-production.yml" up --detach
run_operation "${root}/scripts/health-check.sh" --data-only
