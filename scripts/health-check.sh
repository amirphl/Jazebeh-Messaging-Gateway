#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "${root}/scripts/lib/operations.sh"
data_only=false
compose_mode=false
dry=()
while (($#)); do
    case "$1" in
        --data-only) data_only=true ;;
        --compose) compose_mode=true ;;
        --dry-run) dry=(--dry-run) ;;
        *) echo "Usage: $0 [--data-only] [--compose] [--dry-run]" >&2; exit 2 ;;
    esac
    shift
done
operation_init "health-check" "${dry[@]}"
if [[ "${compose_mode}" == true ]]; then
    require_commands docker
    compose=(docker compose -f "${root}/deploy/compose/production.yml")
    if [[ "${OPERATION_DRY_RUN}" == true ]]; then
        run_operation "${compose[@]}" exec -T api wget -q -O /dev/null http://127.0.0.1:8080/health/ready
        exit 0
    fi
    role_port() {
        case "$1" in
            api) echo 8080 ;;
            outbox-relay) echo 8081 ;;
            submit-worker) echo 8082 ;;
            status-worker) echo 8083 ;;
            inbound-sync-worker) echo 8084 ;;
            refund-worker) echo 8085 ;;
            admin) echo 8086 ;;
        esac
    }
    for role in api outbox-relay submit-worker status-worker inbound-sync-worker refund-worker admin; do
        port="$(role_port "${role}")"
        run_operation "${compose[@]}" exec -T "${role}" \
            wget -q -O /dev/null "http://127.0.0.1:${port}/health/ready"
    done
    if [[ "${data_only}" == true ]]; then
        run_operation "${compose[@]}" exec -T --user postgres postgres pg_isready -U jazebeh_admin -d jazebeh
        run_operation "${compose[@]}" exec -T redis redis-cli --tls --cert /run/secrets/redis_client.crt \
            --key /run/secrets/redis_client.key --cacert /run/secrets/redis_ca.crt -p 6380 ping
    fi
    exit 0
fi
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
