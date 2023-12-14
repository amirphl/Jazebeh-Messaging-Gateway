#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "${root}/scripts/lib/operations.sh"
source "${root}/scripts/lib/remote.sh"
source "${root}/scripts/lib/haproxy.sh"
image=""
node=""
slot=""
inventory=""
dry=()
while (($#)); do
    case "$1" in
        --image) [[ $# -ge 2 ]] || exit 2; image="$2"; shift ;;
        --node) [[ $# -ge 2 ]] || exit 2; node="$2"; shift ;;
        --slot) [[ $# -ge 2 ]] || exit 2; slot="$2"; shift ;;
        --inventory) [[ $# -ge 2 ]] || exit 2; inventory="$2"; shift ;;
        --dry-run) dry=(--dry-run) ;;
        *) echo "Usage: $0 --image IMAGE [--node NODE] [--slot blue|green] --inventory PATH [--dry-run]" >&2; exit 2 ;;
    esac
    shift
done
[[ -n "${image}" && -n "${inventory}" && -f "${inventory}" ]] || {
    echo "Usage: $0 --image IMAGE [--node NODE] [--slot blue|green] --inventory PATH [--dry-run]" >&2
    exit 2
}
[[ "${image}" != *":latest" && "${image}" != "latest" ]] || { echo "use an immutable image reference, not :latest" >&2; exit 2; }
operation_init "blue-green-deploy" ${dry[@]+"${dry[@]}"}
require_commands python3 ssh

haproxy_host="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" haproxy-host)"
[[ -n "${haproxy_host}" ]] || { echo "inventory has no HAProxy host" >&2; exit 1; }
node="${node:-${haproxy_host}}"
[[ "$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-exists "${node}")" == yes ]] || {
    echo "application node is not in the inventory: ${node}" >&2
    exit 1
}
ssh_target="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-field "${node}" ssh)"
active_slot="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-field "${node}" active_slot)"
if [[ -z "${slot}" ]]; then
    [[ "${active_slot}" == blue ]] && slot=green || slot=blue
fi
[[ "${slot}" =~ ^(blue|green)$ ]] || { echo "slot must be blue or green" >&2; exit 2; }
[[ "${slot}" != "${active_slot}" ]] || { echo "slot ${slot} is already active" >&2; exit 2; }
read -r api_port _workers_port <<< "$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" slot "${node}" "${slot}")"

# Pull the immutable image and start the inactive slot's API and workers.
remote_run "${ssh_target}" docker pull "${image}"
remote_run "${ssh_target}" env JAZEBEH_IMAGE="${image}" docker compose -f /var/lib/jazebeh/deploy/compose/app-production.yml \
    up --detach --no-deps "${slot}-api" "${slot}-workers"

# A failed health check must prevent the traffic switch. Health checks run on
# the node against its own slot port.
if [[ "${OPERATION_DRY_RUN}" != true ]]; then
    ready=false
    for _ in $(seq 1 60); do
        if remote_run "${ssh_target}" curl --fail --silent --noproxy "*" --max-time 3 "http://${node}:${api_port}/health/ready" \
            && remote_run "${ssh_target}" curl --fail --silent --noproxy "*" --max-time 3 "http://${node}:${api_port}/version"; then
            ready=true
            break
        fi
        sleep 2
    done
    [[ "${ready}" == true ]] || {
        echo "inactive slot ${slot} failed its health check; traffic was not switched" >&2
        exit 1
    }
fi

# Switch traffic to the new slot and update the inventory.
candidate_inventory="$(mktemp "${inventory}.XXXXXX")"
config="$(mktemp)"
trap 'result=$?; rm -f "${candidate_inventory}" "${config}"; operation_finish "$result"' EXIT
cp -p "${inventory}" "${candidate_inventory}"
python3 "${root}/scripts/lib/inventory.py" --inventory "${candidate_inventory}" set-active-slot "${node}" "${slot}"
haproxy_render_config "${candidate_inventory}" "${config}"
haproxy_ssh="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-field "${haproxy_host}" ssh)"
haproxy_apply_config "${haproxy_ssh}" "${config}"
run_operation mv -f "${candidate_inventory}" "${inventory}"

# Drain the previous slot but keep its container for rollback.
remote_run "${ssh_target}" env JAZEBEH_IMAGE="${image}" docker compose -f /var/lib/jazebeh/deploy/compose/app-production.yml \
    stop "${active_slot}-api" "${active_slot}-workers"
echo "deployed ${slot} on ${node} with ${image}; rollback preserves ${active_slot}"
