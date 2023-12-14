#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "${root}/scripts/lib/operations.sh"
inventory=""
dry=()
with_sentry=false
while (($#)); do
    case "$1" in
        --inventory) [[ $# -ge 2 ]] || exit 2; inventory="$2"; shift ;;
        --with-sentry) with_sentry=true ;;
        --dry-run) dry=(--dry-run) ;;
        *) echo "Usage: $0 --inventory PATH [--with-sentry] [--dry-run]" >&2; exit 2 ;;
    esac
    shift
done
[[ -n "${inventory}" && -f "${inventory}" ]] || { echo "A readable inventory is required" >&2; exit 2; }
operation_init "deploy-observability" ${dry[@]+"${dry[@]}"}
require_commands docker free git
require_environment JAZEBEH_SECRETS_DIR OBS_BIND_ADDRESS
if [[ "${with_sentry}" == true && "${OPERATION_DRY_RUN}" != true ]]; then
    memory_kb="$(awk '/MemTotal/{print $2}' /proc/meminfo)"
    if [[ ${memory_kb} -lt 16000000 ]]; then
        echo "Sentry requires at least 16 GB RAM; 32 GB is preferred for the combined stack" >&2
        exit 1
    fi
fi
run_operation docker compose -f "${root}/deploy/compose/observability-production.yml" config --quiet
run_operation docker compose -f "${root}/deploy/compose/observability-production.yml" up --detach
if [[ "${with_sentry}" == true ]]; then
    sentry_dir="${JAZEBEH_SENTRY_DIR:-/var/lib/jazebeh/sentry}"
    if [[ ! -d "${sentry_dir}/.git" ]]; then
        run_operation git clone --depth 1 --branch 24.11.1 https://github.com/getsentry/self-hosted.git "${sentry_dir}"
    fi
    run_operation git -C "${sentry_dir}" checkout 24.11.1
    run_operation "${sentry_dir}/install.sh"
    run_operation docker compose -f "${sentry_dir}/docker-compose.yml" up --detach
fi
