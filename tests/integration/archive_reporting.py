#!/usr/bin/env python3
import hashlib
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.parse
import uuid

from api_acceptance import request, run


def main():
    binary = str(Path(sys.argv[1]).resolve())
    config = str(Path(sys.argv[2]).resolve())
    migrations = str(Path(sys.argv[3]).resolve())
    database = "jazebeh_archive_" + uuid.uuid4().hex
    work = Path(tempfile.mkdtemp(prefix="jazebeh-archive-test-"))
    archive_root = work / "archive"
    environment = os.environ.copy()
    environment.update({
        "JAZEBEH__ROLE": "admin", "JAZEBEH__CONFIG": config,
        "JAZEBEH__DATABASE__HOST": "127.0.0.1", "JAZEBEH__DATABASE__PORT": "15432",
        "JAZEBEH__DATABASE__DATABASE": database,
        "JAZEBEH__DATABASE__MIGRATIONS_PATH": migrations,
        "JAZEBEH__OBSERVABILITY__ENABLED": "false",
        "JAZEBEH__RETENTION__ARCHIVE_ENABLED": "true",
        "JAZEBEH__RETENTION__ARCHIVE_ROOT": str(archive_root),
        "JAZEBEH__RETENTION__HOT_MESSAGE_MONTHS": "1",
        "JAZEBEH__RETENTION__ARCHIVE_SAFETY_DAYS": "14",
    })
    admin = [binary, "--role", "admin", "--config", config]
    api = None

    def admin_json(command, document=None, expected=0, timeout=90):
        payload = work / "input.json"
        payload.write_text(json.dumps(document or {}))
        result = run(admin + ["--command", command, "--operator", "archive-integration",
                              "--reason", "reporting and archive verification", "--input", str(payload)],
                     environment, expected=expected, timeout=timeout)
        return json.loads(result.stdout) if expected == 0 else None

    def sql(query, expected=0):
        return run(["psql", "-q", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", "-d", database,
                    "-v", "ON_ERROR_STOP=1", "-Atc", query], expected=expected).stdout.strip()

    def accept(port, key, sender_id, client_id, body, reference):
        document = {"client_message_id": client_id, "client_reference": reference,
                    "sender_id": sender_id, "recipient": "989121234567", "body": body,
                    "message_type": "standard"}
        return request(port, "POST", "/v1/messages", document, key,
                       "archive-idem-" + client_id, 202)[1]["message"]["message_id"]

    try:
        run(["createdb", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", database])
        admin_json("migrate")
        tenant = admin_json("tenant-create", {"name": "Archive tenant"})["tenant_id"]
        sender = admin_json("sender-upsert", {"provider_number": "982100009999",
                                               "label": "Archive sender"})["sender_id"]
        admin_json("sender-assign", {"tenant_id": tenant, "sender_id": sender})
        admin_json("provider-bind", {"tenant_id": tenant, "provider_id": "candoo"})
        admin_json("pricing-rule-create", {"tenant_id": tenant, "provider_id": "candoo",
                                            "encoding": "any", "amount_toman": 25,
                                            "rule_version": "archive-v1",
                                            "effective_from": "2020-01-01T00:00:00Z"})
        admin_json("wallet-top-up", {"tenant_id": tenant, "amount_toman": 1000,
                                      "external_reference": "archive-initial", "confirm": True})
        key = admin_json("api-key-create", {"tenant_id": tenant, "name": "archive-key",
                                             "scopes": ["messages:send", "messages:read",
                                                        "reports:read", "inbound:read"],
                                             "requests_per_second": 1000, "burst": 1000})["api_key"]

        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        api_environment = environment.copy()
        api_environment.update({
            "JAZEBEH__ROLE": "api", "JAZEBEH__HTTP__PORT": str(port),
            "JAZEBEH__HTTP__OPENAPI_PATH": str(Path(config).parents[1] / "openapi/openapi-v1.yaml"),
            "JAZEBEH__HTTP__HEALTH_CHECK_INTERVAL_MS": "100",
            "JAZEBEH__KAFKA__BROKERS": "127.0.0.1:19094",
            "JAZEBEH__REDIS__HOST": "127.0.0.1", "JAZEBEH__REDIS__PORT": "16379",
        })
        api = subprocess.Popen([binary], env=api_environment, stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, text=True)
        for _ in range(100):
            if api.poll() is not None:
                raise RuntimeError(f"API exited: {api.communicate()}")
            try:
                request(port, "GET", "/health/live")
                break
            except OSError:
                time.sleep(0.1)
        else:
            raise RuntimeError("API did not become live")

        old_month = sql("SELECT to_char(date_trunc('month', current_date) - interval '2 months', 'YYYY_MM')")
        old_start = sql("SELECT (date_trunc('month', current_date) - interval '2 months')::date::text")
        old_time = sql("SELECT integration.rfc3339((date_trunc('month', current_date) - "
                       "interval '2 months') + interval '15 days' + interval '12 hours')")
        partition = "messages_" + old_month
        suffix = partition.removeprefix("messages_")
        for parent in ("messages", "attempts", "status_observations"):
            sql(f"SELECT messaging.ensure_monthly_partition('{parent}', '{old_start}')")

        delivered = accept(port, key, sender, "archive-delivered", "delivered archive body", "campaign-a")
        failed = accept(port, key, sender, "archive-failed", "failed archive body", "campaign-a")
        current = accept(port, key, sender, "archive-current", "current hot body", "campaign-current")
        for message_id in (delivered, failed):
            sql(f"UPDATE messaging.message_registry SET accepted_at = '{old_time}' WHERE id = '{message_id}'")
            sql(f"UPDATE messaging.messages SET accepted_at = '{old_time}' WHERE id = '{message_id}'")

        sql(f"BEGIN; UPDATE messaging.messages SET status = 'delivered', verification_state = 'verified', "
            f"last_status_at = '{old_time}', delivered_at = '{old_time}' WHERE id = '{delivered}'; "
            f"SELECT finance.post_journal('{tenant}', 'settlement', '{delivered}', 0, -25, '{{}}', '{delivered}'); "
            f"UPDATE finance.message_allocations SET settlement_journal_id = "
            f"(SELECT id FROM finance.journals WHERE message_id = '{delivered}' AND operation = 'settlement') "
            f"WHERE message_id = '{delivered}'; UPDATE messaging.messages SET financial_state = 'charged', "
            f"charged_toman = reserved_toman WHERE id = '{delivered}'; COMMIT")
        sql(f"BEGIN; UPDATE messaging.messages SET status = 'failed', verification_state = 'verified', "
            f"last_status_at = '{old_time}', terminal_status_at = '{old_time}' WHERE id = '{failed}'; "
            f"SELECT finance.post_journal('{tenant}', 'refund', '{failed}', 25, -25, '{{}}', '{failed}'); "
            f"UPDATE finance.message_allocations SET refund_journal_id = "
            f"(SELECT id FROM finance.journals WHERE message_id = '{failed}' AND operation = 'refund') "
            f"WHERE message_id = '{failed}'; UPDATE messaging.messages SET financial_state = 'refunded', "
            f"refunded_toman = reserved_toman WHERE id = '{failed}'; COMMIT")

        for index, message_id in enumerate((delivered, failed), start=1):
            sql(f"INSERT INTO provider.attempts(message_id, message_accepted_at, started_at, "
                f"attempt_number, outcome, finished_at, http_status, provider_code, safe_detail) VALUES "
                f"('{message_id}', '{old_time}', '{old_time}', 1, 'accepted', '{old_time}', 200, "
                f"'ACCEPTED', 'archive-test')")
            sql(f"INSERT INTO messaging.inbound_messages(tenant_id, sender_id, provider_id, "
                f"provider_message_id, from_number, body, received_at) VALUES "
                f"('{tenant}', '{sender}', 'candoo', {1000 + index}, '989121234567', "
                f"'old inbound {index}', '{old_time}')")
        sql(f"INSERT INTO provider.status_observations(message_id, message_accepted_at, observed_at, "
            f"raw_status, raw_code, normalized_status, source, provider_observed_at) "
            f"SELECT '{delivered}', '{old_time}', "
            f"'{old_time}'::timestamptz + (value || ' seconds')::interval, 'PENDING', 2, "
            f"'delivery_pending', 'message_id', '{old_time}'::timestamptz + "
            f"(value || ' seconds')::interval FROM generate_series(1, 1001) value")

        # Terminal messages remain pollable after settlement, so a message accepted
        # in the archived month is still referenced by attempts/status observations in
        # the current month. Pruning the old month must not fail on those references.
        sql(f"INSERT INTO provider.status_observations(message_id, message_accepted_at, observed_at, "
            f"raw_status, raw_code, normalized_status, source) VALUES "
            f"('{delivered}', '{old_time}', clock_timestamp(), 'DELIVERED', 1, 'delivered', 'message_id')")
        sql(f"INSERT INTO provider.attempts(message_id, message_accepted_at, started_at, "
            f"attempt_number, outcome, finished_at, http_status, provider_code) VALUES "
            f"('{failed}', '{old_time}', clock_timestamp(), 2, 'accepted', clock_timestamp(), 200, 'ACCEPTED')")

        from_time = sql("SELECT integration.rfc3339((date_trunc('month', current_date) - interval '2 months')::timestamp)")
        to_time = sql("SELECT integration.rfc3339(clock_timestamp() + interval '1 day')")

        def query(values):
            return urllib.parse.urlencode(values)

        def message_pages():
            items = []
            cursor = None
            while True:
                values = {"from": from_time, "to": to_time, "limit": 1}
                if cursor:
                    values["cursor"] = cursor
                page = request(port, "GET", "/v1/reports/messages?" + query(values), key=key)[1]
                items.extend(page["items"])
                cursor = page["next_cursor"]
                if not cursor:
                    return items

        def snapshot():
            messages = message_pages()
            summaries = {}
            for granularity in ("day", "week", "month", "total"):
                summaries[granularity] = request(
                    port, "GET", "/v1/reports/summary?" + query({
                        "from": from_time, "to": to_time, "granularity": granularity,
                        "provider_id": "candoo", "message_type": "standard",
                        "sender_id": sender, "client_reference": "campaign-a",
                    }), key=key)[1]
            inbound = request(port, "GET", "/v1/inbound-messages?" + query({
                "from": from_time, "to": to_time, "sender_id": sender,
                "from_number": "989121234567", "limit": 100,
            }), key=key)[1]
            return {"messages": messages, "summaries": summaries, "inbound": inbound}

        original = snapshot()
        assert {item["message_id"] for item in original["messages"]} == {delivered, failed, current}
        assert all(item["body"] is None for item in original["messages"])
        by_id = {item["message_id"]: item for item in original["messages"]}
        assert by_id[delivered]["charged_amount_toman"] == 25
        assert by_id[failed]["refunded_amount_toman"] == 25
        assert by_id[current]["financial_state"] == "reserved"
        total = original["summaries"]["total"]["buckets"][0]
        assert total["total_messages"] == 2 and total["charged_amount_toman"] == 25
        assert total["refunded_amount_toman"] == 25
        filtered = request(port, "GET", "/v1/reports/messages?" + query({
            "from": from_time, "to": to_time, "provider_id": "candoo", "message_type": "standard",
            "sender_id": sender, "status": "delivered", "client_reference": "campaign-a",
            "include_body": "true",
        }), key=key)[1]["items"]
        assert len(filtered) == 1 and filtered[0]["message_id"] == delivered
        assert filtered[0]["body"] == "delivered archive body", filtered
        request(port, "GET", "/v1/reports/messages?from=not-a-time&to=" + urllib.parse.quote(to_time),
                key=key, expected=400)

        ledger_before = sql("SELECT count(*) FROM finance.journals")
        audit_before = sql("SELECT count(*) FROM audit.records")
        exported = admin_json("archive-export", {"partition_name": partition})
        archive_file = archive_root / (partition + ".jsonl")
        original_bytes = archive_file.read_bytes()
        original_checksum = hashlib.sha256(original_bytes).hexdigest()
        assert exported["checksum_sha256"] == original_checksum
        assert exported["source_row_count"] == 1007, exported
        assert exported["source_counts"] == {"message": 2, "attempt": 2, "status": 1001, "inbound": 2}
        assert snapshot() == original
        admin_json("reporting-refresh")
        assert sql(f"SELECT charged_toman FROM reporting.daily_rollups WHERE tenant_id = '{tenant}' "
                   f"AND status = 'delivered'") == "25"
        assert sql(f"SELECT refunded_toman FROM reporting.daily_rollups WHERE tenant_id = '{tenant}' "
                   f"AND status = 'failed'") == "25"

        lines = original_bytes.splitlines(keepends=True)
        damaged = b"".join(lines[:1005]) + b"{not-json}\n"
        archive_file.write_bytes(damaged)
        sql(f"UPDATE archive.catalog SET checksum_sha256 = '{hashlib.sha256(damaged).hexdigest()}' "
            f"WHERE partition_name = '{partition}'")
        admin_json("archive-verify", {"partition_name": partition}, expected=2)
        assert sql(f"SELECT status FROM archive.catalog WHERE partition_name = '{partition}'") == "exported"
        assert sql(f"SELECT last_error_code FROM archive.catalog WHERE partition_name = '{partition}'") == "archive_load_failed"
        assert sql(f"SELECT to_regclass('messaging.{partition}') IS NOT NULL") == "t"
        assert snapshot() == original

        archive_file.write_bytes(original_bytes)
        sql(f"UPDATE archive.catalog SET checksum_sha256 = '{original_checksum}' "
            f"WHERE partition_name = '{partition}'")
        verified = admin_json("archive-verify", {"partition_name": partition})
        assert verified["status"] == "archived"
        assert verified["source_row_count"] == verified["archive_row_count"] == 1007
        assert verified["representative_queries"]["message_rows"] == 2
        assert verified["representative_queries"]["summary_buckets"] == 1
        assert verified["representative_queries"]["inbound_rows"] == 1
        replay = admin_json("archive-verify", {"partition_name": partition})
        assert replay["idempotent_replay"] is True and replay["archive_row_count"] == 1007
        assert snapshot() == original
        listed = admin_json("archive-list")["items"][0]
        assert listed["source_counts"] == listed["archive_counts"] == exported["source_counts"]
        assert listed["representative_queries"]["message_rows"] == 2

        archive_file.write_bytes(original_bytes + b"tamper")
        admin_json("archive-prune", {"partition_name": partition, "approve": True}, expected=2)
        assert sql(f"SELECT to_regclass('messaging.{partition}') IS NOT NULL") == "t"
        archive_file.write_bytes(original_bytes)
        admin_json("archive-prune", {"partition_name": partition}, expected=2)
        dry_run = admin_json("archive-prune", {"partition_name": partition, "dry_run": True})
        assert dry_run["eligible"] is True and dry_run["archive_readable"] is True
        assert sql(f"SELECT to_regclass('messaging.{partition}') IS NOT NULL") == "t"

        explain_hot = json.loads(sql(
            f"SET enable_seqscan = off; EXPLAIN (ANALYZE, BUFFERS, FORMAT JSON) "
            f"SELECT id FROM messaging.messages WHERE tenant_id = '{tenant}' "
            f"AND accepted_at >= '{from_time}' AND accepted_at < '{to_time}' "
            f"ORDER BY accepted_at DESC, id DESC LIMIT 100"))
        assert "tenant_id_accepted_at_id_idx" in json.dumps(explain_hot), explain_hot
        explain_filtered = json.loads(sql(
            f"SET enable_seqscan = off; EXPLAIN (ANALYZE, BUFFERS, FORMAT JSON) "
            f"SELECT id FROM messaging.messages WHERE tenant_id = '{tenant}' "
            f"AND provider_id = 'candoo' AND message_type = 'standard' AND sender_id = '{sender}' "
            f"AND status = 'delivered' AND client_reference = 'campaign-a' "
            f"ORDER BY accepted_at DESC, id DESC LIMIT 100"))
        assert "client_reference" in json.dumps(explain_filtered), explain_filtered

        pruned = admin_json("archive-prune", {"partition_name": partition, "approve": True})
        assert pruned["status"] == "pruned" and pruned["archive_copy_retained"] is True
        assert archive_file.read_bytes() == original_bytes
        assert sql(f"SELECT to_regclass('messaging.{partition}') IS NULL") == "t"
        assert sql(f"SELECT to_regclass('provider.attempts_{suffix}') IS NULL") == "t"
        assert sql(f"SELECT to_regclass('provider.status_observations_{suffix}') IS NULL") == "t"
        assert sql(f"SELECT count(*) FROM messaging.inbound_messages WHERE received_at >= "
                   f"'{old_start}' AND received_at < ('{old_start}'::date + interval '1 month')") == "0"
        assert sql("SELECT count(*) FROM finance.journals") == ledger_before
        assert int(sql("SELECT count(*) FROM audit.records")) >= int(audit_before)
        assert sql(f"SELECT count(*) FROM messaging.message_registry WHERE id IN "
                   f"('{delivered}', '{failed}')") == "2"
        assert snapshot() == original
        assert admin_json("archive-prune", {"partition_name": partition,
                                             "approve": True})["idempotent_replay"] is True
        assert admin_json("archive-export", {"partition_name": partition})["idempotent_replay"] is True

        sql("ALTER TABLE archive.messages RENAME TO messages_unavailable")
        request(port, "GET", "/v1/reports/messages?" + query({"from": from_time, "to": to_time}),
                key=key, expected=503)
        sql("ALTER TABLE archive.messages_unavailable RENAME TO messages")
        assert snapshot() == original

        print("Hot/archive parity, rollups, ledger-linked amounts, resumable verification, safe pruning, retention, and query plans passed")
        print("Measured hot keyset plan:", json.dumps(explain_hot[0]["Plan"]["Plans"][0], separators=(",", ":")))
        print("Measured filtered plan:", json.dumps(explain_filtered[0]["Plan"]["Plans"][0], separators=(",", ":")))
    finally:
        if api is not None:
            if api.poll() is None:
                api.terminate()
            stdout, stderr = api.communicate(timeout=20)
            if api.returncode != 0:
                print(f"API shutdown: {stdout} {stderr}", file=sys.stderr)
        run(["dropdb", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app",
             "--if-exists", "--force", database])
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
