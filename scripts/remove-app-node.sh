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
operation_init "remove-app-node-${node}" ${dry[@]+"${dry[@]}"}
require_commands python3 ssh

[[ "$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-exists "${node}")" == yes ]] || {
    echo "application node is not in the inventory: ${node}" >&2
    exit 1
}
egress_ip="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-field "${node}" egress_ip)"
[[ -n "${egress_ip}" ]] || { echo "application node has no egress_ip: ${node}" >&2; exit 1; }

# Update HAProxy (the node may still be listed) and reload.
haproxy_host="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" haproxy-host)"
[[ -n "${haproxy_host}" && "${haproxy_host}" != "${node}" ]] || { echo "cannot remove the HAProxy host before moving HAProxy" >&2; exit 1; }
filtered="$(mktemp "${inventory}.XXXXXX")"
cp -p "${inventory}" "${filtered}"
config="$(mktemp)"
trap 'result=$?; rm -f "${filtered}" "${config}"; operation_finish "$result"' EXIT
python3 - "${inventory}" "${node}" "${filtered}" <<'PY'
import sys
import yaml
with open(sys.argv[1], encoding="utf-8") as handle:
    document = yaml.safe_load(handle)
document["apps"].pop(sys.argv[2], None)
with open(sys.argv[3], "w", encoding="utf-8") as handle:
    yaml.safe_dump(document, handle, sort_keys=False, default_flow_style=False)
PY
haproxy_render_config "${filtered}" "${config}"
haproxy_ssh="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-field "${haproxy_host}" ssh)"
haproxy_apply_config "${haproxy_ssh}" "${config}"
if [[ "${OPERATION_DRY_RUN}" != true ]]; then
    sleep "${JAZEBEH_DRAIN_WAIT_SECONDS:-50}"
fi

# Revoke the node's data-plane access on the data and observability firewalls.
while read -r data_host _data_ip data_ssh; do
    [[ -n "${data_host}" ]] || continue
    remote_run "${data_ssh}" ufw delete allow from "${egress_ip}"
done < <(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" data-hosts)
while read -r obs_host _obs_ip obs_ssh; do
    [[ -n "${obs_host}" ]] || continue
    remote_run "${obs_ssh}" ufw delete allow from "${egress_ip}"
done < <(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" obs-hosts)

run_operation mv -f "${filtered}" "${inventory}"
echo "removed application node ${node}"
