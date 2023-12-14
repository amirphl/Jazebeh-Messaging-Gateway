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
operation_init "drain-app-node-${node}" ${dry[@]+"${dry[@]}"}
require_commands python3 ssh

[[ "$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-exists "${node}")" == yes ]] || {
    echo "application node is not in the inventory: ${node}" >&2
    exit 1
}
ssh_target="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-field "${node}" ssh)"
haproxy_host="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" haproxy-host)"
[[ -n "${haproxy_host}" ]] || { echo "inventory has no HAProxy host" >&2; exit 1; }

# Render the backend without this node and reload HAProxy. HAProxy keeps
# existing connections to the old server until they finish, so in-flight
# requests drain naturally after the reload.
filtered="$(mktemp)"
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
remaining="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${filtered}" list-apps | awk 'NF {n++} END {print n+0}')"
[[ "${remaining}" -gt 0 ]] || { echo "cannot drain the only application node" >&2; exit 1; }
haproxy_render_config "${filtered}" "${config}"
haproxy_ssh="$(python3 "${root}/scripts/lib/inventory.py" --inventory "${inventory}" app-field "${haproxy_host}" ssh)"
haproxy_apply_config "${haproxy_ssh}" "${config}"

# Give in-flight HTTP requests time to complete after the reload.
if [[ "${OPERATION_DRY_RUN}" != true ]]; then
    sleep "${JAZEBEH_DRAIN_WAIT_SECONDS:-10}"
fi

# Stop this node's worker roles so it stops claiming Kafka jobs and releases
# its leases. The API slot keeps serving until shutdown.
remote_run "${ssh_target}" docker compose -f /var/lib/jazebeh/deploy/compose/app-production.yml \
    stop blue-workers green-workers outbox-relay status-worker inbound-sync-worker refund-worker
echo "drained application node ${node}"
