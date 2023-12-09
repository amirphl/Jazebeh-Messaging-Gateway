#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "${root}/scripts/lib/operations.sh"
target="latest"
dry=()
while (($#)); do
    case "$1" in
        --target) [[ $# -ge 2 ]] || exit 2; target="$2"; shift ;;
        --dry-run) dry=(--dry-run) ;;
        *) echo "Usage: $0 [--target latest] [--dry-run]" >&2; exit 2 ;;
    esac
    shift
done
[[ "${target}" == latest ]] || { echo "Only ordered migration to latest is supported" >&2; exit 2; }
operation_init "db-migrate" ${dry[@]+"${dry[@]}"}
require_commands test
gateway="${JAZEBEH_GATEWAY_BIN:-${root}/build/Release/jazebeh-gateway}"
run_operation test -x "${gateway}"
run_operation "${gateway}" --role admin --command migrate --config "${JAZEBEH_CONFIG:-${root}/config/app.development.toml}"
run_operation "${root}/scripts/migration-status.sh"
