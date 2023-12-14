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
operation_init "deploy-data-server" ${dry[@]+"${dry[@]}"}
require_commands docker ufw python3
require_environment JAZEBEH_SECRETS_DIR JAZEBEH_BACKUP_DIR DATA_BIND_ADDRESS KAFKA_ADVERTISED_HOST KAFKA_SERVER_JAAS
run_operation test -d "${JAZEBEH_SECRETS_DIR:-}"
run_operation test -d "${JAZEBEH_BACKUP_DIR:-}"
run_operation docker compose -f "${root}/deploy/compose/data-production.yml" config --quiet

# Data services bind only to DATA_BIND_ADDRESS. Restrict the firewall to the
# registered application egress IPs and approved administration/monitoring
# hosts, for the PostgreSQL/Kafka/Redis ports only.
for ip in \
    $(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" list-apps | awk '{print $2}') \
    $(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" admin-hosts) \
    $(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" monitoring-hosts); do
    [[ -n "${ip}" ]] || continue
    run_operation ufw allow from "${ip}" to any port 5432,9093,6380 proto tcp
done

# Prometheus on the observability host scrapes the data exporters.
while read -r _obs_host obs_ip _obs_ssh; do
    [[ -n "${obs_ip}" ]] || continue
    run_operation ufw allow from "${obs_ip}" to any port 9187,9121 proto tcp
done < <(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" obs-hosts)

run_operation docker compose -f "${root}/deploy/compose/data-production.yml" up --detach
run_operation "${root}/scripts/health-check.sh" --data-only
