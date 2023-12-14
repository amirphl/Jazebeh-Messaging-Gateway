#!/usr/bin/env bash
set -euo pipefail
root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
source "${root}/scripts/lib/operations.sh"
type="differential"
dry=()
while (($#)); do
    case "$1" in
        --type) [[ $# -ge 2 ]] || exit 2; type="$2"; shift ;;
        --dry-run) dry=(--dry-run) ;;
        *) echo "Usage: $0 [--type full|differential|incremental] [--dry-run]" >&2; exit 2 ;;
    esac
    shift
done
[[ "${type}" =~ ^(full|differential|incremental)$ ]] || { echo "Invalid backup type" >&2; exit 2; }
operation_init "backup-${type}" ${dry[@]+"${dry[@]}"}
case "${type}" in
    differential) type=diff ;;
    incremental) type=incr ;;
esac
require_commands docker test
require_environment JAZEBEH_BACKUP_DIR
run_operation test -d "${JAZEBEH_BACKUP_DIR:-}"
compose=(docker compose -f "${root}/deploy/compose/data-production.yml")
pgbackrest=("${compose[@]}" exec -T --user postgres postgres pgbackrest --stanza=jazebeh)
run_operation "${compose[@]}" exec -T --user root postgres \
    install -d -m 0750 -o postgres -g postgres /var/lib/pgbackrest/repo
run_operation "${pgbackrest[@]}" stanza-create
run_operation "${pgbackrest[@]}" --type="${type}" backup
run_operation "${pgbackrest[@]}" --output=json info
run_operation "${pgbackrest[@]}" check
