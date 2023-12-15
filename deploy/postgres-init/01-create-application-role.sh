#!/bin/sh
# Runs once on first initialization of the production PostgreSQL data volume.
# Creates the non-superuser application role the gateway connects with and
# grants it the database privileges the migration runner needs. The password
# is read from the mounted secret file and never logged.
set -eu

db="${POSTGRES_DB:-jazebeh}"
user="${POSTGRES_USER:-jazebeh_admin}"
password_file="${POSTGRES_APP_PASSWORD_FILE:-/run/secrets/postgres_password}"

if [ ! -r "${password_file}" ]; then
    echo "application password file is missing: ${password_file}" >&2
    exit 1
fi
password="$(cat "${password_file}")"
[ -n "${password}" ] || { echo "application password is empty" >&2; exit 1; }

# Double any single quotes so the password is a valid SQL string literal.
escaped="$(printf '%s' "${password}" | sed "s/'/''/g")"

psql -v ON_ERROR_STOP=1 --username "${user}" --dbname "${db}" <<SQL
DO \$\$
BEGIN
    IF NOT EXISTS (SELECT 1 FROM pg_roles WHERE rolname = 'jazebeh_app') THEN
        CREATE ROLE jazebeh_app LOGIN;
    END IF;
END
\$\$;
ALTER ROLE jazebeh_app PASSWORD '${escaped}';
GRANT CONNECT, CREATE ON DATABASE ${db} TO jazebeh_app;
SQL
