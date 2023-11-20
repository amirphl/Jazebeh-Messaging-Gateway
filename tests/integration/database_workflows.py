#!/usr/bin/env python3
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import uuid


def run(command, environment=None, expected=0, timeout=45):
    result = subprocess.run(command, capture_output=True, text=True, env=environment, timeout=timeout)
    if result.returncode != expected:
        raise RuntimeError(
            f"command {command[:3]} expected {expected}, got {result.returncode}: "
            f"{result.stdout} {result.stderr}"
        )
    return result


def psql(database, query, expected=0):
    return run(
        ["psql", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", "-d", database,
         "-v", "ON_ERROR_STOP=1", "-Atc", query],
        expected=expected,
    )


def main():
    binary = str(Path(sys.argv[1]).resolve())
    config = str(Path(sys.argv[2]).resolve())
    migrations = Path(sys.argv[3]).resolve()
    database = "jazebeh_test_" + uuid.uuid4().hex
    environment = os.environ.copy()
    environment.update({
        "JAZEBEH__ROLE": "admin",
        "JAZEBEH__CONFIG": config,
        "JAZEBEH__DATABASE__HOST": "127.0.0.1",
        "JAZEBEH__DATABASE__PORT": "15432",
        "JAZEBEH__DATABASE__DATABASE": database,
        "JAZEBEH__OBSERVABILITY__ENABLED": "false",
    })
    admin = [binary, "--role", "admin", "--config", config]
    work = Path(tempfile.mkdtemp(prefix="jazebeh-db-test-"))
    migration_copy = work / "migrations"
    migration_copy.mkdir()
    environment["JAZEBEH__DATABASE__MIGRATIONS_PATH"] = str(migration_copy)
    try:
        run(["createdb", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", database])
        shutil.copy(migrations / "V001__schemas_and_migrations.sql", migration_copy)
        before = json.loads(run(admin + ["--command", "migration-status"], environment).stdout)
        assert not before[0]["applied"]
        assert psql(database, "SELECT to_regnamespace('integration') IS NULL").stdout.strip() == "t"
        first = run(admin + ["--command", "migrate"], environment)
        assert len(json.loads(first.stdout)) == 1
        ordered = sorted(migrations.glob("V*.sql"))
        for migration in ordered[:-1]:
            shutil.copy(migration, migration_copy)
        previous = json.loads(run(admin + ["--command", "migrate"], environment).stdout)
        assert len(previous) == len(ordered) - 1 and all(item["applied"] for item in previous)
        for migration in ordered:
            shutil.copy(migration, migration_copy)
        duplicate = migration_copy / "V002__duplicate.sql"
        duplicate.write_text("SELECT 1;")
        run(admin + ["--command", "migrate"], environment, expected=2)
        duplicate.unlink()
        left = subprocess.Popen(admin + ["--command", "migrate"], env=environment,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        right = subprocess.Popen(admin + ["--command", "migrate"], env=environment,
                                 stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        left_output = left.communicate(timeout=60)
        right_output = right.communicate(timeout=60)
        assert left.returncode == 0, left_output
        assert right.returncode == 0, right_output
        statuses = json.loads(run(admin + ["--command", "migration-status"], environment).stdout)
        assert len(statuses) == len(list(migrations.glob("V*.sql")))
        assert all(item["applied"] for item in statuses)

        psql(database, "INSERT INTO integration.schema_migrations "
                       "(version, description, checksum, execution_ms) "
                       "VALUES ('V998', 'missing local migration', repeat('0', 64), 0)")
        run(admin + ["--command", "migration-status"], environment, expected=2)
        psql(database, "DELETE FROM integration.schema_migrations WHERE version = 'V998'")

        bad_checksum = work / "checksum-migrations"
        shutil.copytree(migration_copy, bad_checksum)
        with (bad_checksum / "V001__schemas_and_migrations.sql").open("a") as changed:
            changed.write("\n-- checksum must reject this modification\n")
        environment["JAZEBEH__DATABASE__MIGRATIONS_PATH"] = str(bad_checksum)
        run(admin + ["--command", "migration-status"], environment, expected=2)
        environment["JAZEBEH__DATABASE__MIGRATIONS_PATH"] = str(migration_copy)
        (migration_copy / "V999__rollback_check.sql").write_text(
            "CREATE TABLE identity.rollback_check(id integer);\nINVALID SQL THAT MUST ROLL BACK;\n"
        )
        run(admin + ["--command", "migrate"], environment, expected=2)
        assert psql(database, "SELECT to_regclass('identity.rollback_check') IS NULL").stdout.strip() == "t"
        assert psql(database, "SELECT count(*) FROM integration.schema_migrations WHERE version = 'V999'").stdout.strip() == "0"
        (migration_copy / "V999__rollback_check.sql").unlink()

        def admin_json(command, document, operator="integration", reason="automated verification"):
            payload = work / "input.json"
            payload.write_text(json.dumps(document))
            result = run(admin + ["--command", command, "--operator", operator,
                                  "--reason", reason, "--input", str(payload)], environment)
            return json.loads(result.stdout)

        tenant = admin_json("tenant-create", {"name": "Integration Tenant"})
        tenant_id = tenant["tenant_id"]
        for filters in ({}, {"tenant_id": tenant_id}):
            records = admin_json("audit-query", dict(filters, limit=1))["items"]
            assert len(records) == 1 and records[0]["tenant_id"] == tenant_id
        sender = admin_json("sender-upsert", {"provider_number": "982100001234", "label": "Test sender"})
        admin_json("sender-assign", {"tenant_id": tenant_id, "sender_id": sender["sender_id"]})
        admin_json("provider-bind", {"tenant_id": tenant_id, "provider_id": "candoo"})
        key = admin_json("api-key-create", {
            "tenant_id": tenant_id, "name": "integration-key",
            "scopes": ["messages:send", "messages:read", "account:read", "reports:read", "senders:read", "inbound:read"],
            "requests_per_second": 100, "burst": 100,
        })
        assert key["api_key"].startswith("jzb_")
        admin_json("pricing-rule-create", {
            "tenant_id": tenant_id, "provider_id": "candoo", "encoding": "any",
            "amount_toman": 25, "rule_version": "integration-v1",
            "effective_from": "2020-01-01T00:00:00Z", "breakdown": {"purpose": "integration-test"},
        })
        top_up = {"tenant_id": tenant_id, "amount_toman": 10000,
                  "external_reference": "integration-top-up-1", "confirm": True}
        first_top_up = admin_json("wallet-top-up", top_up)
        second_top_up = admin_json("wallet-top-up", top_up)
        assert first_top_up["available_amount_toman"] == 10000
        assert second_top_up["available_amount_toman"] == 10000
        assert second_top_up["idempotent_replay"] is True
        reconciliation = admin_json("finance-reconcile", {})
        assert reconciliation["healthy"] is True, reconciliation
        psql(database, f"UPDATE finance.wallets SET available_toman = 0 WHERE tenant_id = '{tenant_id}'", expected=1)
        psql(database, "UPDATE finance.journals SET reference = 'mutation' WHERE reference = 'integration-top-up-1'", expected=1)
        revoke = admin_json("api-key-revoke", {"api_key_id": key["api_key_id"]})
        assert revoke["revoked"] is True
        print("fresh upgrade, concurrent migration lock, rollback, checksums, identity, finance, and immutability passed")
    finally:
        run(["dropdb", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", "--if-exists", "--force", database])
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
