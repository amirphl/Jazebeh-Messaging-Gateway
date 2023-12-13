#!/usr/bin/env bash
set -euo pipefail

OPERATION_NAME="operation"
OPERATION_DRY_RUN=false
OPERATION_STARTED_AT=""

operation_init() {
    OPERATION_NAME="$1"
    OPERATION_STARTED_AT="$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    OPERATION_DRY_RUN=false
    shift
    while (($#)); do
        case "$1" in
            --dry-run) OPERATION_DRY_RUN=true ;;
            *) return 2 ;;
        esac
        shift
    done
    trap operation_finish EXIT
}

operation_finish() {
    local result="${1:-$?}"
    local audit_dir="${JAZEBEH_AUDIT_DIR:-${TMPDIR:-/tmp}/jazebeh-audit}"
    mkdir -p "${audit_dir}"
    local operator="${SUDO_USER:-${USER:-unknown}}"
    local host
    host="$(hostname)"
    printf '{"operation":"%s","operator":"%s","host":"%s","started_at":"%s","result":%d,"dry_run":%s}\n' \
        "${OPERATION_NAME}" "${operator}" "${host}" "${OPERATION_STARTED_AT}" "${result}" \
        "${OPERATION_DRY_RUN}" >> "${audit_dir}/operations.jsonl"
    return "${result}"
}

require_commands() {
    # Dry-run only prints the commands that would execute, so the tools they
    # invoke need not exist on the machine running the dry-run.
    [[ "${OPERATION_DRY_RUN}" == true ]] && return 0
    local command_name
    for command_name in "$@"; do
        command -v "${command_name}" >/dev/null 2>&1 || {
            printf 'Missing required command: %s\n' "${command_name}" >&2
            return 1
        }
    done
}

run_operation() {
    if [[ "${OPERATION_DRY_RUN}" == true ]]; then
        printf 'DRY-RUN:'
        printf ' %q' "$@"
        printf '\n'
    else
        "$@"
    fi
}

require_environment() {
    # Dry-run prints commands without executing them; environment is only
    # required for the real run.
    [[ "${OPERATION_DRY_RUN}" == true ]] && return 0
    local name
    for name in "$@"; do
        if [[ -z "${!name:-}" ]]; then
            printf 'Required environment variable is not set: %s\n' "${name}" >&2
            return 1
        fi
    done
}
