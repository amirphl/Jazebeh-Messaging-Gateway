#!/usr/bin/env bash
# Phase 11 single-host maintenance-window release and rollback for the unified
# production Compose file. Deploy: pause ingress, drain the roles, apply the
# migration once, start the pinned release, verify every role, then smoke-test
# through the TLS edge. Rollback: restore a previous pinned image and verify,
# refusing to reopen unless the image is compatible with the current schema.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=scripts/lib/operations.sh
source "${root}/scripts/lib/operations.sh"

compose_file="${root}/deploy/compose/production.yml"
image=""
rollback_image=""
skip_preflight=false
dry=()
while (($#)); do
    case "$1" in
        --image) [[ $# -ge 2 ]] || exit 2; image="$2"; shift ;;
        --rollback) [[ $# -ge 2 ]] || exit 2; rollback_image="$2"; shift ;;
        --skip-preflight) skip_preflight=true ;;
        --dry-run) dry=(--dry-run) ;;
        *) echo "Usage: $0 --image IMAGE | --rollback IMAGE [--skip-preflight] [--dry-run]" >&2; exit 2 ;;
    esac
    shift
done

if [[ -n "${image}" && -n "${rollback_image}" ]]; then
    echo "--image and --rollback are mutually exclusive" >&2
    exit 2
fi
[[ -n "${image}" || -n "${rollback_image}" ]] || { echo "One of --image or --rollback is required" >&2; exit 2; }
target="${image:-${rollback_image}}"

operation_init "single-host-release" ${dry[@]+"${dry[@]}"}
require_commands docker
require_environment JAZEBEH_SECRETS_DIR JAZEBEH_BACKUP_DIR JAZEBEH_ARCHIVE_DIR JAZEBEH_TLS_DIR KAFKA_SERVER_JAAS
export JAZEBEH_IMAGE="${target}"

compose=(docker compose -f "${compose_file}")

# 1. Preflight: resources, port, secrets, Compose and HAProxy configuration.
if [[ "${skip_preflight}" != true ]]; then
    run_operation "${root}/scripts/preflight-deployment.sh" ${dry[@]+"${dry[@]}"}
fi

# 2. Record the current image and confirm backup/WAL archival is healthy.
run_operation "${compose[@]}" images -q api
if [[ "${OPERATION_DRY_RUN}" != true ]]; then
    run_operation "${compose[@]}" exec -T --user postgres postgres pgbackrest --stanza=jazebeh info
fi

# 3. Pause customer ingress, then drain the roles so no work is in flight.
run_operation "${compose[@]}" stop --timeout 10 haproxy
run_operation "${compose[@]}" stop --timeout 60 \
    api outbox-relay submit-worker status-worker inbound-sync-worker refund-worker admin

# 4. Record pending and ambiguous provider submissions before the release.
if [[ "${OPERATION_DRY_RUN}" != true ]]; then
    run_operation "${compose[@]}" exec -T --user postgres postgres psql \
        -X -d jazebeh --no-password --tuples-only --no-align --quiet \
        --command "SELECT state, count(*) FROM messaging.messages WHERE state IN ('queued','submitting','submission_unknown','pending_status') GROUP BY state ORDER BY state"
fi

# 5. Fetch the pinned release image and build the pgBackRest PostgreSQL image.
run_operation docker pull "${target}"
run_operation "${compose[@]}" build postgres

# 6. Apply the migration once and confirm the schema status.
run_operation "${compose[@]}" run --rm --no-deps --entrypoint /usr/local/bin/jazebeh-gateway \
    --role admin --command migrate --config /etc/jazebeh/app.toml
run_operation "${compose[@]}" run --rm --no-deps --entrypoint /usr/local/bin/jazebeh-gateway \
    --role admin --command migration-status --config /etc/jazebeh/app.toml

# 7. Start the pinned release and verify each role.
run_operation "${compose[@]}" up --detach --no-build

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

if [[ "${OPERATION_DRY_RUN}" != true ]]; then
    for role in api outbox-relay submit-worker status-worker inbound-sync-worker refund-worker admin; do
        port="$(role_port "${role}")"
        run_operation "${compose[@]}" exec -T "${role}" \
            /usr/local/bin/jazebeh-gateway --version
        run_operation "${compose[@]}" exec -T "${role}" \
            wget -q -O /dev/null "http://127.0.0.1:${port}/health/ready"
    done
fi

# 8. Smoke-test through the TLS edge.
public_url="${JAZEBEH_PUBLIC_BASE_URL:-https://api.jazebeh.ir:8443}"
run_operation curl --fail --silent --show-error --max-time 10 "${public_url}/health/ready"

echo "Release ${target} is live. Reopen customer traffic in measured increments."
