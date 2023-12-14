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
        --inventory) [[ $# -ge 2 ]] || exit 2; inventory="$2"; shift ;;
        --dry-run) dry=(--dry-run) ;;
        -*) echo "Usage: $0 NODE --inventory PATH [--dry-run]" >&2; exit 2 ;;
        *) [[ -z "${node}" ]] || { echo "unexpected argument: $1" >&2; exit 2; }; node="$1" ;;
    esac
    shift
done
[[ -n "${node}" && -n "${inventory}" && -f "${inventory}" ]] || { echo "Usage: $0 NODE --inventory PATH [--dry-run]" >&2; exit 2; }
operation_init "register-app-node-${node}" ${dry[@]+"${dry[@]}"}
require_commands python3 ssh

[[ "$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-exists "${node}")" == yes ]] || {
    echo "application node is not in the inventory: ${node}" >&2
    exit 1
}
egress_ip="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-field "${node}" egress_ip)"
ssh_target="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-field "${node}" ssh)"
[[ -n "${egress_ip}" ]] || { echo "application node has no egress_ip: ${node}" >&2; exit 1; }

# Allow the node's static egress IP on the data and observability firewalls.
while read -r data_host _data_ip data_ssh; do
    [[ -n "${data_host}" ]] || continue
    remote_run "${data_ssh}" ufw allow from "${egress_ip}"
done < <(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" data-hosts)
while read -r obs_host _obs_ip obs_ssh; do
    [[ -n "${obs_host}" ]] || continue
    remote_run "${obs_ssh}" ufw allow from "${egress_ip}"
done < <(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" obs-hosts)

# Render the HAProxy configuration with the node included, validate and reload.
haproxy_host="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" haproxy-host)"
[[ -n "${haproxy_host}" ]] || { echo "inventory has no HAProxy host" >&2; exit 1; }
haproxy_ssh="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-field "${haproxy_host}" ssh)"
config="$(mktemp)"
trap 'result=$?; rm -f "${config}"; operation_finish "$result"' EXIT
haproxy_render_config "${inventory}" "${config}"
haproxy_apply_config "${haproxy_ssh}" "${config}"
echo "registered application node ${node} (egress ${egress_ip})"
