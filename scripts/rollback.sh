#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "${root}/scripts/lib/operations.sh"
source "${root}/scripts/lib/remote.sh"
source "${root}/scripts/lib/haproxy.sh"
node=""
inventory=""
dry=()
while (($#)); do
    case "$1" in
        --node) [[ $# -ge 2 ]] || exit 2; node="$2"; shift ;;
        --inventory) [[ $# -ge 2 ]] || exit 2; inventory="$2"; shift ;;
        --dry-run) dry=(--dry-run) ;;
        *) echo "Usage: $0 --node NODE --inventory PATH [--dry-run]" >&2; exit 2 ;;
    esac
    shift
done
[[ -n "${node}" && -n "${inventory}" && -f "${inventory}" ]] || { echo "Usage: $0 --node NODE --inventory PATH [--dry-run]" >&2; exit 2; }
operation_init "rollback-${node}" ${dry[@]+"${dry[@]}"}
require_commands python3 ssh

[[ "$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-exists "${node}")" == yes ]] || {
    echo "application node is not in the inventory: ${node}" >&2
    exit 1
}
haproxy_host="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" haproxy-host)"
[[ -n "${haproxy_host}" ]] || { echo "inventory has no HAProxy host" >&2; exit 1; }
ssh_target="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-field "${node}" ssh)"
active_slot="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-field "${node}" active_slot)"
[[ "${active_slot}" == blue ]] && previous=green || previous=blue
read -r api_port _workers_port <<< "$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" slot "${node}" "${previous}")"

# Restart the stopped previous slot with its preserved image. Never touch the
# database: rollback only switches traffic back.
remote_run "${ssh_target}" docker compose -f /var/lib/jazebeh/deploy/compose/app-production.yml \
    start "${previous}-api" "${previous}-workers"

if [[ "${OPERATION_DRY_RUN}" != true ]]; then
    for _ in $(seq 1 60); do
        remote_run "${ssh_target}" curl --fail --silent --noproxy "*" --max-time 3 "http://${node}:${api_port}/health/ready" \
            && break
        sleep 2
    done
    remote_run "${ssh_target}" curl --fail --silent --noproxy "*" --max-time 3 "http://${node}:${api_port}/health/ready" || {
        echo "previous slot ${previous} failed its health check; rollback aborted" >&2
        exit 1
    }
fi

# Switch traffic back to the previous slot.
candidate_inventory="$(mktemp "${inventory}.XXXXXX")"
config="$(mktemp)"
trap 'result=$?; rm -f "${candidate_inventory}" "${config}"; operation_finish "$result"' EXIT
cp -p "${inventory}" "${candidate_inventory}"
python3 "${root}/scripts/lib/inventory.py" --inventory "${candidate_inventory}" set-active-slot "${node}" "${previous}"
haproxy_render_config "${candidate_inventory}" "${config}"
haproxy_ssh="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-field "${haproxy_host}" ssh)"
haproxy_apply_config "${haproxy_ssh}" "${config}"
run_operation mv -f "${candidate_inventory}" "${inventory}"
remote_run "${ssh_target}" docker compose -f /var/lib/jazebeh/deploy/compose/app-production.yml \
    stop "${active_slot}-api" "${active_slot}-workers"
echo "rolled back ${node} to ${previous}"
