#!/usr/bin/env bash
# Phase 11 deployment preflight and TLS checks for the single-host production
# Compose file. Default mode runs the pre-deploy checks: host resources, the
# HTTPS port, secrets, the Compose project and the HAProxy configuration.
# `--verify-tls URL` checks the served certificate chain and expiry and probes
# /health/ready through the TLS edge.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# shellcheck source=scripts/lib/operations.sh
source "${root}/scripts/lib/operations.sh"

compose_file="${root}/deploy/compose/production.yml"
tls_url=""
dry=()
while (($#)); do
    case "$1" in
        --verify-tls) [[ $# -ge 2 ]] || exit 2; tls_url="$2"; shift ;;
        --dry-run) dry=(--dry-run) ;;
        *) echo "Usage: $0 [--verify-tls URL] [--dry-run]" >&2; exit 2 ;;
    esac
    shift
done

operation_init "deployment-preflight" ${dry[@]+"${dry[@]}"}

if [[ -n "${tls_url}" ]]; then
    require_commands curl openssl
    port="${JAZEBEH_PUBLIC_PORT:-8443}"
    run_operation bash -c "echo | openssl s_client -connect \"${tls_url}:${port}\" -servername \"${tls_url}\" 2>/dev/null | openssl x509 -noout -subject -issuer -dates"
    run_operation curl --fail --silent --show-error --max-time 10 "https://${tls_url}:${port}/health/ready"
    exit 0
fi

require_commands docker
require_environment JAZEBEH_SECRETS_DIR JAZEBEH_BACKUP_DIR JAZEBEH_ARCHIVE_DIR JAZEBEH_TLS_DIR JAZEBEH_IMAGE KAFKA_SERVER_JAAS

run_operation "${root}/scripts/check-host-resources.sh"

# The HTTPS listener port must be free before deployment.
port="${JAZEBEH_PUBLIC_PORT:-8443}"
if [[ "${OPERATION_DRY_RUN}" == true ]]; then
    run_operation ss -ltn
else
    if command -v ss >/dev/null 2>&1; then
        if ss -ltn | awk '{print $4}' | grep -q ":${port}\$"; then
            echo "Port ${port} is already in use" >&2
            exit 1
        fi
    elif command -v lsof >/dev/null 2>&1; then
        if lsof -nP -iTCP:"${port}" -sTCP:LISTEN >/dev/null 2>&1; then
            echo "Port ${port} is already in use" >&2
            exit 1
        fi
    else
        echo "Neither ss nor lsof is available to verify port ${port}" >&2
        exit 1
    fi
fi

run_operation test -d "${JAZEBEH_SECRETS_DIR:-}"
run_operation test -d "${JAZEBEH_BACKUP_DIR:-}"
run_operation test -d "${JAZEBEH_ARCHIVE_DIR:-}"
run_operation test -d "${JAZEBEH_TLS_DIR:-}"
run_operation test -r "${JAZEBEH_TLS_DIR:-}/jazebeh.pem"

# Required secrets, all mounted read-only into the containers.
for secret in postgres_admin_password postgres_password postgres_server.crt \
    postgres_server.key postgres_ca.crt postgres_client.crt postgres_client.key \
    kafka_username kafka_password kafka_ca.crt kafka_keystore.p12 \
    kafka_keystore_credentials kafka_truststore.p12 kafka_truststore_credentials \
    kafka-client.properties redis_password redis_ca.crt redis_server.crt \
    redis_server.key redis_client.crt redis_client.key redis.acl \
    redis_exporter_password postgres_exporter_dsn candoo_api_key sentry_dsn \
    grafana_admin_password; do
    run_operation test -r "${JAZEBEH_SECRETS_DIR:-}/${secret}"
done

run_operation docker compose -f "${compose_file}" config --quiet
# Validate the rendered HAProxy configuration in its own pinned image.
run_operation docker run --rm --entrypoint haproxy \
    -v "${root}/deploy/haproxy-single.cfg:/usr/local/etc/haproxy/haproxy.cfg:ro" \
    haproxy:2.9.11-alpine -c -f /usr/local/etc/haproxy/haproxy.cfg
