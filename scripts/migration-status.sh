#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "${root}/scripts/lib/operations.sh"
dry=()
while (($#)); do
    case "$1" in
        --dry-run) dry=(--dry-run) ;;
        *) echo "Usage: $0 [--dry-run]" >&2; exit 2 ;;
    esac
    shift
done
operation_init "migration-status" ${dry[@]+"${dry[@]}"}
gateway="${JAZEBEH_GATEWAY_BIN:-${root}/build/Release/jazebeh-gateway}"
run_operation test -x "${gateway}"
run_operation "${gateway}" --role admin --command migration-status --config "${JAZEBEH_CONFIG:-${root}/config/app.development.toml}"
