#!/usr/bin/env bash
# Helpers to run commands on a remote host (or locally) with dry-run support.

# remote_run TARGET COMMAND [ARGS...]
# Run COMMAND on TARGET via ssh, or locally when TARGET is empty or "local".
remote_run() {
    local target="$1"
    shift
    if [[ -z "${target}" || "${target}" == "local" ]]; then
        run_operation "$@"
    else
        local quoted=""
        local arg
        for arg in "$@"; do
            quoted+="$(printf '%q ' "${arg}")"
        done
        run_operation ssh -o BatchMode=yes -o ConnectTimeout=10 "${target}" "${quoted}"
    fi
}

# remote_copy_to TARGET SOURCE DESTINATION
# Copy SOURCE to DESTINATION on TARGET (or locally).
remote_copy_to() {
    local target="$1" source="$2" destination="$3"
    if [[ -z "${target}" || "${target}" == "local" ]]; then
        run_operation install -m 0644 "${source}" "${destination}"
    else
        run_operation scp -o BatchMode=yes "${source}" "${target}:${destination}"
    fi
}
