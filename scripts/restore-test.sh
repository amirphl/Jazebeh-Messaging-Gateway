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
operation_init "restore-test" ${dry[@]+"${dry[@]}"}
require_commands docker
require_environment JAZEBEH_BACKUP_DIR

compose=(docker compose -f "${root}/deploy/compose/data-production.yml")
if [[ "${OPERATION_DRY_RUN}" == true ]]; then
    echo "DRY-RUN: restore into an isolated PostgreSQL container and verify its data"
    exit 0
fi

image="$("${compose[@]}" images -q postgres)"
[[ -n "${image}" ]] || { echo "production PostgreSQL image is unavailable" >&2; exit 1; }

# Restore and replay archived WAL in a container with no network and a
# read-only repository. The scratch cluster lives in the container itself.
container="$(docker run --detach --network none --user postgres \
    --mount "type=bind,source=${JAZEBEH_BACKUP_DIR},target=/var/lib/pgbackrest,readonly" \
    --entrypoint /bin/sh "${image}" -ec '
        pgbackrest --stanza=jazebeh --pg1-path=/tmp/restore --type=immediate \
            --target-action=promote restore
        exec postgres -D /tmp/restore -c archive_mode=off -c ssl=off \
            -c listen_addresses= -c unix_socket_directories=/tmp
    ')"
cleanup() {
    local result=$?
    docker rm -f -v "${container}" >/dev/null 2>&1 || true
    operation_finish "${result}"
}
trap cleanup EXIT

psql=(docker exec -i "${container}" psql -X -h /tmp -U jazebeh_admin -d jazebeh
    --no-password --tuples-only --no-align --quiet --set ON_ERROR_STOP=1)
ready=false
for _ in $(seq 1 60); do
    if [[ "$(docker inspect -f '{{.State.Running}}' "${container}")" != true ]]; then
        break
    fi
    if [[ "$("${psql[@]}" -c 'SELECT NOT pg_is_in_recovery()' 2>/dev/null)" == t ]]; then
        ready=true
        break
    fi
    sleep 2
done
if [[ "${ready}" != true ]]; then
    docker logs "${container}" >&2
    echo "restored cluster did not finish recovery" >&2
    exit 1
fi

violations="$("${psql[@]}" <<'SQL'
SELECT 'missing tables: ' || count(*) FROM pg_tables WHERE schemaname IN ('identity','messaging','provider','finance','reporting','archive','audit') HAVING count(*) < 20;
SELECT 'unbalanced journals: ' || count(*) FROM finance.journals j
WHERE (SELECT coalesce(sum(debit_toman),0) FROM finance.entries e WHERE e.journal_id = j.id)
   <> (SELECT coalesce(sum(credit_toman),0) FROM finance.entries e WHERE e.journal_id = j.id)
HAVING count(*) > 0;
SELECT 'wallet mismatches: ' || count(*) FROM finance.wallets w
WHERE w.available_toman <> (SELECT coalesce(sum(CASE WHEN a.kind='available' THEN e.debit_toman-e.credit_toman END),0)
       FROM finance.accounts a JOIN finance.entries e ON e.account_id=a.id WHERE a.tenant_id=w.tenant_id)
   OR w.reserved_toman <> (SELECT coalesce(sum(CASE WHEN a.kind='reserved' THEN e.debit_toman-e.credit_toman END),0)
       FROM finance.accounts a JOIN finance.entries e ON e.account_id=a.id WHERE a.tenant_id=w.tenant_id)
HAVING count(*) > 0;
SELECT 'missing registry entries: ' || count(*) FROM messaging.messages m
WHERE NOT EXISTS (SELECT 1 FROM messaging.message_registry r WHERE r.id = m.id)
HAVING count(*) > 0;
SELECT 'invalid archive states: ' || count(*) FROM archive.catalog WHERE status NOT IN ('exporting','exported','verified','archived','pruned')
HAVING count(*) > 0;
SQL
)"
if [[ -n "${violations}" ]]; then
    printf 'Restore integrity checks failed:\n%s\n' "${violations}" >&2
    exit 1
fi
echo "restore test passed"
