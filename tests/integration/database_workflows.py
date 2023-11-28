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
        ["psql", "-q", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", "-d", database,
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
        race_tenant = admin_json("tenant-create", {"name": "Pricing race tenant"})["tenant_id"]
        race_input = work / "pricing-race.json"
        race_input.write_text(json.dumps({
            "tenant_id": race_tenant, "provider_id": "candoo", "encoding": "any",
            "amount_toman": 30, "rule_version": "race-v1", "effective_from": "2020-01-01T00:00:00Z",
        }))
        race_command = admin + ["--command", "pricing-rule-create", "--operator", "integration",
                                "--reason", "concurrent rule creation", "--input", str(race_input)]
        racers = [subprocess.Popen(race_command, env=environment, stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE, text=True) for _ in range(2)]
        race_results = [racer.communicate(timeout=30) for racer in racers]
        assert sorted(racer.returncode for racer in racers) == [0, 2], race_results
        assert psql(database, f"SELECT count(*) FROM finance.pricing_rules WHERE tenant_id = '{race_tenant}'").stdout.strip() == "1"
        admin_json("pricing-rule-create", {"tenant_id": race_tenant, "provider_id": "candoo",
                   "encoding": "any", "sender_id": sender["sender_id"], "amount_toman": 40,
                   "rule_version": "sender", "effective_from": "2020-01-01T00:00:00Z"})
        ambiguous = work / "ambiguous-pricing.json"
        ambiguous.write_text(json.dumps({"tenant_id": race_tenant, "provider_id": "candoo",
            "encoding": "any", "message_type": "standard", "amount_toman": 50,
            "rule_version": "type", "effective_from": "2020-01-01T00:00:00Z"}))
        run(admin + ["--command", "pricing-rule-create", "--operator", "integration",
                     "--reason", "ambiguous tariff", "--input", str(ambiguous)], environment, expected=2)
        top_up = {"tenant_id": tenant_id, "amount_toman": 10000,
                  "external_reference": "integration-top-up-1", "confirm": True}
        first_top_up = admin_json("wallet-top-up", top_up)
        second_top_up = admin_json("wallet-top-up", top_up)
        assert first_top_up["available_amount_toman"] == 10000
        assert second_top_up["available_amount_toman"] == 10000
        assert second_top_up["idempotent_replay"] is True
        unconfirmed = work / "unconfirmed.json"
        unconfirmed.write_text(json.dumps(dict(top_up, confirm=False)))
        run(admin + ["--command", "wallet-top-up", "--operator", "integration",
                     "--reason", "confirmation required", "--input", str(unconfirmed)], environment,
            expected=2)
        conflict = work / "conflict.json"
        conflict.write_text(json.dumps(dict(top_up, amount_toman=10001)))
        run(admin + ["--command", "wallet-top-up", "--operator", "integration",
                     "--reason", "idempotency conflict", "--input", str(conflict)], environment,
            expected=2)
        assert psql(database, f"SELECT count(*) FROM finance.wallets WHERE tenant_id = '{tenant_id}'").stdout.strip() == "1"
        assert psql(database, f"SELECT count(*) FROM finance.accounts WHERE tenant_id = '{tenant_id}'").stdout.strip() == "3"
        assert psql(database, "SELECT count(*) FROM (SELECT j.id FROM finance.journals j JOIN finance.entries e ON e.journal_id = j.id GROUP BY j.id HAVING sum(e.debit_toman) <> sum(e.credit_toman)) bad").stdout.strip() == "0"

        financial_tenant = admin_json("tenant-create", {"name": "Financial operation tenant"})["tenant_id"]
        financial_top_up = {"tenant_id": financial_tenant, "amount_toman": 1000,
                            "external_reference": "financial-operations-top-up", "confirm": True}
        admin_json("wallet-top-up", financial_top_up)

        def post(operation, reference, available, reserved, message="NULL", expected=0):
            query = (f"SELECT finance.post_journal('{financial_tenant}', '{operation}', '{reference}', "
                     f"{available}, {reserved}, '{{}}', {message})")
            return psql(database, query, expected=expected)

        # Operation-specific amounts are part of the ledger invariant.
        registry_id = psql(database, f"INSERT INTO messaging.message_registry(id, tenant_id, client_message_id, accepted_at) VALUES (gen_random_uuid(),'{financial_tenant}', 'financial-operation-message', clock_timestamp()) RETURNING id").stdout.strip()
        post("top_up", "invalid-reserved-top-up", 0, 1, expected=1)
        post("reservation", "invalid-unbacked-reservation", -1, 0, expected=1)
        post("settlement", "invalid-settlement", 1, -1,
             message=f"'{registry_id}'", expected=1)

        # Roll back the reservation with the invalid operation so it does not leave
        # an unallocated balance in the test database.
        psql(database, f"BEGIN; SELECT finance.post_journal('{financial_tenant}', 'reservation', 'financial-reservation', -400, 400, '{{}}', NULL); SELECT finance.post_journal('{financial_tenant}', 'settlement', 'unallocated-message', 0, -1, '{{}}', '{registry_id}'); COMMIT", expected=1)
        assert admin_json("finance-reconcile", {})["healthy"] is True

        overflow_tenant = admin_json("tenant-create", {"name": "Overflow tenant"})["tenant_id"]
        maximum = 9223372036854775807
        admin_json("wallet-top-up", {"tenant_id": overflow_tenant, "amount_toman": maximum,
                                     "external_reference": "overflow-max", "confirm": True})
        overflow_input = work / "overflow.json"
        overflow_input.write_text(json.dumps({"tenant_id": overflow_tenant, "amount_toman": 1,
                                               "external_reference": "overflow-one", "confirm": True}))
        run(admin + ["--command", "wallet-top-up", "--operator", "integration",
                     "--reason", "overflow must be rejected", "--input", str(overflow_input)], environment,
            expected=2)
        assert psql(database, f"SELECT available_toman FROM finance.wallets WHERE tenant_id='{overflow_tenant}'").stdout.strip() == str(maximum)
        psql(database, f"BEGIN; SELECT finance.post_journal('{overflow_tenant}', 'reservation', 'max-reserve', -1, 1, '{{}}', NULL); SELECT finance.post_journal('{overflow_tenant}', 'top_up', 'max-total', 1, 0, '{{}}', NULL); COMMIT", expected=1)

        reconciliation = admin_json("finance-reconcile", {})
        assert reconciliation["healthy"] is True, reconciliation
        psql(database, f"UPDATE finance.wallets SET available_toman = 0 WHERE tenant_id = '{tenant_id}'", expected=1)
        psql(database, f"DELETE FROM finance.wallets WHERE tenant_id = '{tenant_id}'", expected=1)
        psql(database, f"BEGIN; SET LOCAL jazebeh.finance_write = 'on'; UPDATE finance.wallets SET available_toman = 1 WHERE tenant_id = '{tenant_id}'; COMMIT", expected=1)
        psql(database, "UPDATE finance.journals SET reference = 'mutation' WHERE reference = 'integration-top-up-1'", expected=1)
        psql(database, "INSERT INTO finance.entries(journal_id, account_id, debit_toman, credit_toman) "
                       "SELECT e.journal_id, e.account_id, e.debit_toman, e.credit_toman FROM finance.entries e "
                       "JOIN finance.journals j ON j.id = e.journal_id WHERE j.reference = 'integration-top-up-1' LIMIT 1", expected=1)
        psql(database, f"INSERT INTO finance.journals(tenant_id, operation, reference, available_delta_toman, reserved_delta_toman) VALUES ('{financial_tenant}', 'correction', 'journal-without-entries', 1, -1)", expected=1)
        final_reconciliation = admin_json("finance-reconcile", {})
        assert final_reconciliation["healthy"] is True
        revoke = admin_json("api-key-revoke", {"api_key_id": key["api_key_id"]})
        assert revoke["revoked"] is True
        print("fresh upgrade, concurrent migration lock, rollback, checksums, identity, finance, and immutability passed")
    finally:
        run(["dropdb", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", "--if-exists", "--force", database])
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
