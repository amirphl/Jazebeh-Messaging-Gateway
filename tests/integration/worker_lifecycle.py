#!/usr/bin/env python3
import json
import os
from pathlib import Path
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import uuid

from api_acceptance import request, run


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def main():
    binary = str(Path(sys.argv[1]).resolve())
    config = str(Path(sys.argv[2]).resolve())
    migrations = str(Path(sys.argv[3]).resolve())
    mock_script = str(Path(sys.argv[4]).resolve())
    database = "jazebeh_worker_" + uuid.uuid4().hex
    work = Path(tempfile.mkdtemp(prefix="jazebeh-worker-test-"))
    api_key_file = work / "provider-key"
    api_key_file.write_text(uuid.uuid4().hex)
    environment = os.environ.copy()
    environment.update({
        "JAZEBEH__ROLE": "admin", "JAZEBEH__CONFIG": config,
        "JAZEBEH__DATABASE__HOST": "127.0.0.1", "JAZEBEH__DATABASE__PORT": "15432",
        "JAZEBEH__DATABASE__DATABASE": database,
        "JAZEBEH__DATABASE__MIGRATIONS_PATH": migrations,
        "JAZEBEH__OBSERVABILITY__ENABLED": "false",
        "JAZEBEH__KAFKA__BROKERS": "127.0.0.1:19094",
        "JAZEBEH__KAFKA__CONSUMER_GROUP_PREFIX": database,
        "JAZEBEH__KAFKA__INITIAL_OFFSET": "latest",
        "JAZEBEH__REDIS__HOST": "127.0.0.1", "JAZEBEH__REDIS__PORT": "16379",
        "JAZEBEH__CANDOO__ENABLED": "true", "JAZEBEH__CANDOO__API_KEY_FILE": str(api_key_file),
        "JAZEBEH__CANDOO__MAX_MESSAGES_PER_SECOND": "100",
        "JAZEBEH__CANDOO__MAX_REQUESTS_PER_SECOND": "100",
        "JAZEBEH__CANDOO__REQUEST_TIMEOUT_MS": "300",
        "JAZEBEH__CANDOO__RECONCILIATION_DELAY_MS": "100",
        "JAZEBEH__CANDOO__RECONCILIATION_MAX_AGE_HOURS": "1",
        "JAZEBEH__CANDOO__RETRY_BASE_MS": "1", "JAZEBEH__CANDOO__RETRY_MAX_MS": "5",
        "JAZEBEH__CANDOO__BATCH_FLUSH_MS": "20",
        "JAZEBEH__CANDOO__FIRST_STATUS_POLL_MINUTES": "1",
        "JAZEBEH__CANDOO__STATUS_POLL_INTERVAL_SECONDS": "1",
        "JAZEBEH__CANDOO__VERIFICATION_MINUTES": "120",
        "JAZEBEH__FINANCE__REFUND_MIN_AGE_HOURS": "0",
        "JAZEBEH__FINANCE__REFUND_SCHEDULE": "* * * * *",
    })
    mock_port = free_port()
    environment["JAZEBEH__CANDOO__BASE_URL"] = f"http://127.0.0.1:{mock_port}"
    admin = [binary, "--role", "admin", "--config", config]

    def admin_json(command, document):
        payload = work / "input.json"
        payload.write_text(json.dumps(document))
        result = run(admin + ["--command", command, "--operator", "worker-integration",
                              "--reason", "worker lifecycle verification", "--input", str(payload)], environment)
        return json.loads(result.stdout)

    def sql(query):
        return run(["psql", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", "-d", database,
                    "-v", "ON_ERROR_STOP=1", "-Atc", query]).stdout.strip()

    processes = []
    mock = None
    try:
        run(["createdb", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", database])
        run(admin + ["--command", "migrate"], environment)
        tenant = admin_json("tenant-create", {"name": "Worker tenant"})["tenant_id"]
        sender = admin_json("sender-upsert", {"provider_number": "982100009999", "label": "Worker sender"})
        admin_json("sender-assign", {"tenant_id": tenant, "sender_id": sender["sender_id"]})
        admin_json("provider-bind", {"tenant_id": tenant, "provider_id": "candoo"})
        admin_json("pricing-rule-create", {"tenant_id": tenant, "provider_id": "candoo", "encoding": "any",
                                            "amount_toman": 25, "rule_version": "worker-v1",
                                            "effective_from": "2020-01-01T00:00:00Z"})
        admin_json("wallet-top-up", {"tenant_id": tenant, "amount_toman": 10000,
                                      "external_reference": "worker-initial", "confirm": True})
        key = admin_json("api-key-create", {"tenant_id": tenant, "name": "worker-key",
                                             "scopes": ["messages:send", "messages:read", "account:read", "inbound:read"],
                                             "requests_per_second": 1000, "burst": 1000})["api_key"]
        other_tenant = admin_json("tenant-create", {"name": "Other inbound tenant"})["tenant_id"]
        other_key = admin_json("api-key-create", {"tenant_id": other_tenant, "name": "other-inbound",
                                                   "scopes": ["inbound:read"],
                                                   "requests_per_second": 1000, "burst": 1000})["api_key"]

        mock_environment = os.environ.copy()
        mock_environment.update({"HOST": "127.0.0.1", "PORT": str(mock_port)})
        mock = subprocess.Popen([sys.executable, mock_script], env=mock_environment,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        for _ in range(50):
            try:
                request(mock_port, "GET", "/health")
                break
            except OSError:
                time.sleep(0.1)

        def start(role, overrides=None):
            port = free_port()
            role_environment = environment.copy()
            if overrides:
                role_environment.update(overrides)
            role_environment.update({"JAZEBEH__ROLE": role, "JAZEBEH__HTTP__PORT": str(port),
                                     "JAZEBEH__HTTP__HEALTH_CHECK_INTERVAL_MS": "100"})
            process = subprocess.Popen([binary], env=role_environment, stdout=subprocess.PIPE,
                                       stderr=subprocess.PIPE, text=True)
            processes.append((role, process))
            for _ in range(100):
                if process.poll() is not None:
                    stdout, stderr = process.communicate()
                    raise RuntimeError(f"{role} exited: {stdout} {stderr}")
                try:
                    request(port, "GET", "/health/live")
                    return process
                except OSError:
                    time.sleep(0.1)
            raise RuntimeError(f"{role} did not become live")

        api_port = free_port()
        api_environment = environment.copy()
        api_environment.update({"JAZEBEH__ROLE": "api", "JAZEBEH__HTTP__PORT": str(api_port),
                                "JAZEBEH__HTTP__HEALTH_CHECK_INTERVAL_MS": "100"})
        api = subprocess.Popen([binary], env=api_environment, stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, text=True)
        processes.append(("api", api))
        for _ in range(100):
            try:
                request(api_port, "GET", "/health/live")
                break
            except OSError:
                time.sleep(0.1)
        for role in ["outbox-relay", "submit-worker", "status-worker", "inbound-sync-worker", "refund-worker"]:
            start(role)
        start("refund-worker")
        time.sleep(2)
        assert sql("SELECT count(*) FROM integration.process_leases WHERE role = 'refund-worker'") == "1"
        assert sql("SELECT count(DISTINCT owner) FROM integration.process_leases WHERE role = 'refund-worker'") == "1"
        reconciliation_deadline = time.time() + 10
        while time.time() < reconciliation_deadline:
            if sql("SELECT value_text FROM integration.worker_metrics WHERE role = 'refund-worker' AND metric = 'last_daily_reconciliation'") != "":
                break
            time.sleep(0.2)
        assert sql("SELECT value_text FROM integration.worker_metrics WHERE role = 'refund-worker' AND metric = 'last_daily_reconciliation'") != ""

        def send(client_id, body):
            document = {"client_message_id": client_id, "sender_id": sender["sender_id"],
                        "recipient": "989121234567", "body": body, "message_type": "standard"}
            accepted = request(api_port, "POST", "/v1/messages", document, key,
                               "worker-idem-" + client_id, 202)[1]
            return accepted["message"]["message_id"]

        def wait_for(message_id, column, expected, timeout=40):
            deadline = time.time() + timeout
            while time.time() < deadline:
                value = sql(f"SELECT {column} FROM messaging.messages WHERE id = '{message_id}'")
                if value == expected:
                    return
                time.sleep(0.2)
            detail = sql(f"SELECT status || '/' || verification_state || '/' || coalesce(last_error_code, '') || '/' || coalesce(next_status_poll_at::text, '') || '/' || coalesce(verification_deadline::text, '') FROM messaging.messages WHERE id = '{message_id}'")
            raise RuntimeError(f"{message_id}: {column} did not become {expected}; got {value}; detail={detail}")

        def force_status(message_id):
            customer_id = sql(f"SELECT provider_customer_id FROM messaging.messages WHERE id = '{message_id}'")
            try:
                direct = request(mock_port, "POST", "/api/v3.0.1/get-status-customer-id",
                                 [int(customer_id)], key="diagnostic")
                print(f"direct status response: {direct[1]}", flush=True)
            except Exception as direct_error:
                print(f"direct status error: {direct_error}", flush=True)
            sql(f"UPDATE messaging.messages SET next_status_poll_at = clock_timestamp(), "
                f"verification_deadline = clock_timestamp() - interval '1 second' WHERE id = '{message_id}'")

        # Events already available when submission resumes must share one bounded provider batch.
        submit_process = next(process for role, process in processes if role == "submit-worker")
        submit_process.send_signal(signal.SIGSTOP)
        requests_before = request(mock_port, "GET", "/__control/stats", key="diagnostic")[1][
            "submission_requests"]
        cadence_first = send("batch-cadence-first", "batch cadence first")
        cadence_second = send("batch-cadence-second", "batch cadence second")
        deadline = time.time() + 20
        while time.time() < deadline:
            if sql(f"SELECT count(*) FROM integration.outbox WHERE aggregate_id IN "
                   f"('{cadence_first}', '{cadence_second}') AND published_at IS NOT NULL") == "2":
                break
            time.sleep(0.05)
        else:
            raise RuntimeError("batching test events were not published")
        started = time.monotonic()
        submit_process.send_signal(signal.SIGCONT)
        wait_for(cadence_first, "status", "provider_accepted", timeout=10)
        wait_for(cadence_second, "status", "provider_accepted", timeout=10)
        requests_after = request(mock_port, "GET", "/__control/stats", key="diagnostic")[1][
            "submission_requests"]
        assert requests_after == requests_before + 1, (requests_before, requests_after)
        assert time.monotonic() - started < 1

        # A failed inbox transaction must be retried before later offsets can pass it.
        sql("CREATE FUNCTION integration.fail_inbox_test() RETURNS trigger LANGUAGE plpgsql AS $$ BEGIN RAISE EXCEPTION 'injected inbox failure'; END $$")
        sql("CREATE TRIGGER fail_inbox_test BEFORE INSERT ON integration.inbox FOR EACH ROW EXECUTE FUNCTION integration.fail_inbox_test()")
        retry_first = send("inbox-retry-first", "inbox retry first")
        retry_second = send("inbox-retry-second", "inbox retry second")
        deadline = time.time() + 20
        while time.time() < deadline:
            if sql(f"SELECT count(*) FROM integration.outbox WHERE aggregate_id IN ('{retry_first}', '{retry_second}') AND published_at IS NOT NULL") == "2":
                break
            time.sleep(0.2)
        else:
            raise RuntimeError("inbox failure test events were not published")
        time.sleep(3)
        sql("DROP TRIGGER fail_inbox_test ON integration.inbox")
        sql("DROP FUNCTION integration.fail_inbox_test()")
        wait_for(retry_first, "status", "provider_accepted", timeout=25)
        wait_for(retry_second, "status", "provider_accepted", timeout=25)

        for named_role, named_process in list(processes):
            if named_role == "outbox-relay":
                named_process.send_signal(signal.SIGTERM)
                named_process.communicate(timeout=10)
                processes.remove((named_role, named_process))
        start("outbox-relay", {"JAZEBEH__KAFKA__BROKERS": "127.0.0.1:1",
                               "JAZEBEH__KAFKA__CONNECT_TIMEOUT_MS": "100"})
        delivered = send("delivered", "MOCK_DELIVERED")
        outage_deadline = time.time() + 20
        while time.time() < outage_deadline:
            if sql(f"SELECT coalesce(last_error_code, '') FROM integration.outbox WHERE aggregate_id = '{delivered}'") == "kafka_delivery_failed":
                break
            time.sleep(0.2)
        assert sql(f"SELECT published_at IS NULL FROM integration.outbox WHERE aggregate_id = '{delivered}'") == "t"
        assert sql(f"SELECT status FROM messaging.messages WHERE id = '{delivered}'") == "accepted"
        # A long broker outage must not permanently suppress an accepted event.
        sql(f"UPDATE integration.outbox SET attempts = 19, lease_owner = NULL, lease_expires_at = NULL WHERE aggregate_id = '{delivered}'")
        deadline = time.time() + 25
        while time.time() < deadline:
            if int(sql(f"SELECT attempts FROM integration.outbox WHERE aggregate_id = '{delivered}'")) >= 20:
                time.sleep(11)
                break
            time.sleep(0.2)
        assert sql(f"SELECT dead_lettered_at IS NULL FROM integration.outbox WHERE aggregate_id = '{delivered}'") == "t"
        sql(f"UPDATE messaging.messages SET accepted_at = accepted_at - interval '2 minutes' WHERE id = '{delivered}'")
        time.sleep(35)
        assert sql(f"SELECT status FROM messaging.messages WHERE id = '{delivered}'") == "accepted"
        assert sql(f"SELECT count(*) FROM provider.attempts WHERE message_id = '{delivered}'") == "0"
        sql(f"UPDATE messaging.messages m SET accepted_at = r.accepted_at FROM messaging.message_registry r WHERE m.id = '{delivered}' AND r.id = m.id")
        for named_role, named_process in list(processes):
            if named_role == "outbox-relay":
                named_process.send_signal(signal.SIGTERM)
                named_process.communicate(timeout=10)
                processes.remove((named_role, named_process))
        sql(f"UPDATE integration.outbox SET lease_owner = NULL, lease_expires_at = NULL WHERE aggregate_id = '{delivered}'")
        start("outbox-relay")
        wait_for(delivered, "status", "provider_accepted")
        assert sql(f"SELECT verification_deadline >= provider_accepted_at + interval '59 minutes' FROM messaging.messages WHERE id = '{delivered}'") == "t"
        assert sql(f"SELECT next_status_poll_at >= provider_accepted_at + interval '59 seconds' FROM messaging.messages WHERE id = '{delivered}'") == "t"
        submit_payload = json.loads(sql(f"SELECT payload::text FROM integration.outbox WHERE aggregate_id = '{delivered}' AND event_type = 'message.submit.requested'"))
        assert set(submit_payload) <= {"event_id", "message_id", "tenant_id", "accepted_at", "correlation_id", "trace_id"}
        assert submit_payload["message_id"] == delivered
        assert not {"body", "recipient", "sender_number", "api_key"}.intersection(submit_payload)
        force_status(delivered)
        wait_for(delivered, "financial_state", "charged")
        assert sql(f"SELECT count(*) FROM finance.journals WHERE message_id = '{delivered}' AND operation = 'settlement'") == "1"
        force_status(delivered)
        time.sleep(3)
        assert sql(f"SELECT count(*) FROM finance.journals WHERE message_id = '{delivered}' AND operation = 'settlement'") == "1"
        assert sql(f"SELECT count(*) FROM provider.status_observations WHERE message_id = '{delivered}'") >= "2"
        assert sql(f"SELECT count(*) FROM provider.status_observations WHERE message_id = '{delivered}' AND source = 'message_id' AND provider_observed_at IS NOT NULL") >= "2"

        delivered_customer = sql(f"SELECT provider_customer_id FROM messaging.messages WHERE id = '{delivered}'")
        original_journal = sql(f"SELECT id || '/' || available_delta_toman || '/' || reserved_delta_toman || '/' || created_at FROM finance.journals WHERE message_id = '{delivered}' AND operation = 'settlement'")
        request(mock_port, "POST", "/__control/status",
                {"customerId": int(delivered_customer), "statusCode": 3}, key="diagnostic")
        force_status(delivered)
        wait_for(delivered, "status", "manual_review")
        assert sql(f"SELECT financial_state || '/' || verification_state || '/' || finance_review FROM messaging.messages WHERE id = '{delivered}'") == "review/manual_review/true"
        assert sql(f"SELECT raw_status || '/' || raw_code || '/' || normalized_status FROM provider.status_observations WHERE message_id = '{delivered}' ORDER BY observed_at DESC LIMIT 1") == "FAILED/3/failed"
        assert sql(f"SELECT id || '/' || available_delta_toman || '/' || reserved_delta_toman || '/' || created_at FROM finance.journals WHERE message_id = '{delivered}' AND operation = 'settlement'") == original_journal
        assert sql(f"SELECT count(*) FROM finance.journals WHERE message_id = '{delivered}' AND operation = 'settlement'") == "1"
        assert sql(f"SELECT count(*) FROM finance.journals WHERE message_id = '{delivered}' AND operation IN ('refund', 'release')") == "0"

        failed = send("failed", "MOCK_FAILED")
        wait_for(failed, "status", "provider_accepted")
        # Another message's reservation must not permit a second finalization.
        duplicate = (f"SELECT finance.post_journal('{tenant}', 'settlement', 'second-settlement', "
                     f"0, -25, '{{}}', '{delivered}')")
        run(["psql", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", "-d", database,
             "-v", "ON_ERROR_STOP=1", "-Atc", duplicate], expected=1)
        force_status(failed)
        wait_for(failed, "financial_state", "refunded", timeout=75)
        assert sql(f"SELECT count(*) FROM finance.journals WHERE message_id = '{failed}' AND operation = 'refund'") == "1"
        terminal_status_at = sql(f"SELECT terminal_status_at FROM messaging.messages WHERE id = '{failed}'")
        assert terminal_status_at
        force_status(failed)
        time.sleep(3)
        assert sql(f"SELECT terminal_status_at FROM messaging.messages WHERE id = '{failed}'") == terminal_status_at
        assert sql(f"SELECT count(*) FROM finance.journals WHERE message_id = '{failed}' AND operation = 'refund'") == "1"
        assert sql(f"SELECT count(*) FROM integration.outbox WHERE aggregate_id = '{failed}' AND event_type = 'message.status.changed' AND payload->>'status' = 'failed'") == "1"

        # A stale lease on a terminal message must still be recovered by housekeeping.
        sql(f"UPDATE messaging.messages SET lease_owner = 'expired-worker', "
            f"lease_expires_at = clock_timestamp() - interval '1 second', "
            f"next_status_poll_at = clock_timestamp() + interval '1 hour' WHERE id = '{failed}'")
        terminal_recovery_deadline = time.time() + 40
        while time.time() < terminal_recovery_deadline:
            if sql(f"SELECT coalesce(lease_owner, '') FROM messaging.messages WHERE id = '{failed}'") == "":
                break
            time.sleep(0.2)
        assert sql(f"SELECT coalesce(lease_owner, '') FROM messaging.messages WHERE id = '{failed}'") == ""

        rejected = send("rejected", "MOCK_REJECT")
        wait_for(rejected, "financial_state", "released")
        assert sql(f"SELECT count(*) FROM finance.journals WHERE message_id = '{rejected}' AND operation = 'release'") == "1"
        assert sql(f"SELECT count(*) FROM finance.journals WHERE message_id = '{rejected}' AND operation = 'refund'") == "0"

        ambiguous = send("ambiguous", "MOCK_TIMEOUT")
        deadline = time.time() + 40
        while time.time() < deadline:
            if sql(f"SELECT count(*) FROM provider.attempts WHERE message_id = '{ambiguous}' AND outcome = 'ambiguous'") == "1":
                break
            time.sleep(0.2)
        force_status(ambiguous)
        wait_for(ambiguous, "financial_state", "charged")
        assert sql(f"SELECT count(*) FROM provider.attempts WHERE message_id = '{ambiguous}'") == "1"
        sql(f"UPDATE messaging.messages SET lease_owner = 'expired-worker', lease_expires_at = clock_timestamp() - interval '1 second', next_status_poll_at = clock_timestamp() + interval '1 hour' WHERE id = '{ambiguous}'")
        recovery_deadline = time.time() + 40
        while time.time() < recovery_deadline:
            if sql(f"SELECT coalesce(lease_owner, '') FROM messaging.messages WHERE id = '{ambiguous}'") == "":
                break
            time.sleep(0.2)
        assert sql(f"SELECT coalesce(lease_owner, '') FROM messaging.messages WHERE id = '{ambiguous}'") == ""
        assert sql(f"SELECT count(*) FROM finance.journals WHERE message_id = '{ambiguous}' AND operation = 'settlement'") == "1"

        expired = send("expired-ambiguous", "MOCK_PENDING")
        wait_for(expired, "status", "provider_accepted")
        sql(f"BEGIN; UPDATE provider.attempts SET started_at = clock_timestamp() - interval '2 hours' WHERE message_id = '{expired}'; "
            f"UPDATE messaging.messages SET status = 'submission_unknown', provider_customer_id = -1, next_status_poll_at = clock_timestamp() WHERE id = '{expired}'; COMMIT")
        wait_for(expired, "status", "manual_review")
        assert sql(f"SELECT financial_state FROM messaging.messages WHERE id = '{expired}'") == "reserved"

        # A worker that died mid-submission must recover with the configured verification window.
        stuck = send("stuck-submitting", "stuck submitting")
        wait_for(stuck, "status", "provider_accepted")
        sql(f"BEGIN; UPDATE messaging.messages SET status = 'submitting', lease_owner = 'dead-worker', "
            f"lease_expires_at = clock_timestamp() - interval '1 second', verification_deadline = NULL, "
            f"provider_customer_id = -1, provider_message_id = NULL, "
            f"next_status_poll_at = clock_timestamp() WHERE id = '{stuck}'; COMMIT")
        wait_for(stuck, "status", "submission_unknown", timeout=45)
        recovered_minutes = int(sql(f"SELECT floor(extract(epoch FROM "
                                    f"(verification_deadline - clock_timestamp())) / 60)::bigint "
                                    f"FROM messaging.messages WHERE id = '{stuck}'"))
        assert 118 <= recovered_minutes <= 121, recovered_minutes

        submit_events = int(sql(f"SELECT count(*) FROM integration.outbox WHERE aggregate_id = '{delivered}' AND event_type = 'message.submit.requested'"))
        attempt_count = sql(f"SELECT count(*) FROM provider.attempts WHERE message_id = '{delivered}'")
        sql(f"UPDATE integration.outbox SET published_at = NULL, dead_lettered_at = NULL, lease_expires_at = NULL "
            f"WHERE aggregate_id = '{delivered}' AND event_type = 'message.submit.requested'")
        deadline = time.time() + 20
        while time.time() < deadline:
            if sql(f"SELECT published_at IS NOT NULL FROM integration.outbox WHERE aggregate_id = '{delivered}' AND event_type = 'message.submit.requested'") == "t":
                break
            time.sleep(0.2)
        else:
            raise RuntimeError("duplicate event was not republished")
        time.sleep(2)
        assert sql(f"SELECT count(*) FROM integration.outbox WHERE aggregate_id = '{delivered}' AND event_type = 'message.submit.requested'") == str(submit_events)
        assert sql(f"SELECT count(*) FROM provider.attempts WHERE message_id = '{delivered}'") == attempt_count
        invalid_event_id = sql("SELECT gen_random_uuid()")
        invalid_payload = json.dumps({"event_id": invalid_event_id})
        sql(f"INSERT INTO integration.outbox(id, event_type, aggregate_id, partition_key, payload) VALUES ('{invalid_event_id}', 'message.submit.requested', '{delivered}', '{delivered}', '{invalid_payload}')")
        invalid_deadline = time.time() + 20
        while time.time() < invalid_deadline:
            if sql(f"SELECT count(*) FROM integration.dead_letters WHERE reason_code = 'invalid_event' AND event_id = '{invalid_event_id}'") != "0":
                break
            time.sleep(0.2)
        assert sql(f"SELECT count(*) FROM integration.dead_letters WHERE reason_code = 'invalid_event' AND event_id = '{invalid_event_id}'") == "1"
        assert sql(f"SELECT kafka_partition IS NOT NULL AND kafka_offset IS NOT NULL FROM integration.dead_letters WHERE event_id = '{invalid_event_id}'") == "t"

        deadline = time.time() + 20
        while time.time() < deadline and sql("SELECT count(*) FROM messaging.inbound_messages") != "2":
            time.sleep(0.2)
        assert sql("SELECT count(*) FROM messaging.inbound_messages") == "2"
        assert sql(f"SELECT count(*) FROM messaging.inbound_messages WHERE tenant_id <> '{tenant}'") == "0"
        first_inbound = request(api_port, "GET", "/v1/inbound-messages?limit=1", key=key)[1]
        assert len(first_inbound["items"]) == 1 and first_inbound["next_cursor"]
        second_inbound = request(api_port, "GET", "/v1/inbound-messages?limit=1&cursor=" + first_inbound["next_cursor"], key=key)[1]
        assert len(second_inbound["items"]) == 1
        assert first_inbound["items"][0]["inbound_message_id"] != second_inbound["items"][0]["inbound_message_id"]
        filtered_inbound = request(api_port, "GET", "/v1/inbound-messages?from_number=989121234567&sender_id=" + sender["sender_id"], key=key)[1]
        assert len(filtered_inbound["items"]) == 1
        assert request(api_port, "GET", "/v1/inbound-messages", key=other_key)[1]["items"] == []
        request(api_port, "GET", "/v1/inbound-messages?cursor=invalid", key=key, expected=400)
        request(api_port, "GET", "/v1/inbound-messages?from=not-a-time", key=key, expected=400)
        request(api_port, "GET", "/v1/inbound-messages?from=2026-02-01T00%3A00%3A00Z&to=2026-01-01T00%3A00%3A00Z", key=key, expected=400)
        drain_deadline = time.time() + 20
        while time.time() < drain_deadline:
            if sql("SELECT value_text FROM integration.worker_metrics WHERE role = 'outbox-relay' AND metric = 'unpublished'") == "0":
                break
            time.sleep(0.2)
        assert sql("SELECT value_text FROM integration.worker_metrics WHERE role = 'outbox-relay' AND metric = 'unpublished'") == "0"
        assert sql("SELECT value_text FROM integration.worker_metrics WHERE role = 'outbox-relay' AND metric = 'oldest_unpublished_age_seconds'") != ""
        assert sql("SELECT value_text FROM integration.worker_metrics WHERE role = 'recovery' AND metric = 'queued'") != ""
        assert sql("SELECT value_text FROM integration.worker_metrics WHERE role = 'recovery' AND metric = 'oldest_queued_age_seconds'") != ""
        balance = admin_json("provider-balance", {})
        assert balance["balance"] == "1000000"
        reconciliation = admin_json("finance-reconcile", {})
        assert reconciliation["healthy"] is True, reconciliation
        assert sql("SELECT value_text FROM integration.worker_metrics WHERE role = 'refund-worker' AND metric = 'last_daily_reconciliation'") != ""
        assert sql("SELECT value_text FROM integration.worker_metrics WHERE role = 'refund-worker' AND metric = 'daily_reconciliation_healthy'") == "true"
        assert sql("SELECT value_text FROM integration.worker_metrics WHERE role = 'refund-worker' AND metric = 'daily_reconciliation_discrepancies'") == "0"
        print("Kafka outbox/inbox, status observations, correction review, exactly-once finance, daily reconciliation, and isolated inbound paging passed")
    finally:
        for role, process in processes:
            if process.poll() is None:
                process.send_signal(signal.SIGTERM)
        for role, process in processes:
            try:
                stdout, stderr = process.communicate(timeout=20)
                if process.returncode != 0 or "worker iteration failed" in stdout or "worker database iteration failed" in stdout:
                    print(f"{role} shutdown output: {stdout} {stderr}", file=sys.stderr)
            except subprocess.TimeoutExpired:
                process.kill()
                process.communicate()
        if mock:
            if mock.poll() is None:
                mock.terminate()
            mock_stdout, mock_stderr = mock.communicate(timeout=5)
            if mock_stdout or mock_stderr:
                print(f"mock output: {mock_stdout} {mock_stderr}", file=sys.stderr)
        run(["dropdb", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", "--if-exists", "--force", database])
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
