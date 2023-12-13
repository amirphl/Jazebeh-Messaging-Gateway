#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "${root}/scripts/lib/operations.sh"
data_only=false
dry=()
while (($#)); do
    case "$1" in
        --data-only) data_only=true ;;
        --dry-run) dry=(--dry-run) ;;
        *) echo "Usage: $0 [--data-only] [--dry-run]" >&2; exit 2 ;;
    esac
    shift
done
operation_init "health-check" "${dry[@]}"
require_commands curl psql redis-cli
if [[ "${OPERATION_DRY_RUN}" == true ]]; then
    run_operation curl --fail --silent --show-error --max-time 5 "http://127.0.0.1:8080/health/ready"
    exit 0
fi
if [[ "${data_only}" == true ]]; then
    pg_host="${JAZEBEH_DB_HOST:-127.0.0.1}"
    pg_database="${JAZEBEH_DB_NAME:-jazebeh}"
    pg_user="${JAZEBEH_DB_USER:-jazebeh_app}"
    psql --host "${pg_host}" --username "${pg_user}" --dbname "${pg_database}" \
        --command "SELECT 1" --no-password --tuples-only --quiet
    redis-cli --host "${JAZEBEH_REDIS_HOST:-127.0.0.1}" ping | grep -q PONG
else
    for port in 8080 8081 8082 8083 8084 8085 8086; do
        curl --fail --silent --show-error --max-time 5 "http://127.0.0.1:${port}/health/ready" >/dev/null
    done
    curl --fail --silent --show-error --max-time 5 "http://127.0.0.1:8080/openapi-v1.yaml" >/dev/null
fi
