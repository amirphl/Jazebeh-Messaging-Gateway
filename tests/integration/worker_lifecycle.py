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
        "JAZEBEH__REDIS__HOST": "127.0.0.1", "JAZEBEH__REDIS__PORT": "16379",
        "JAZEBEH__CANDOO__ENABLED": "true", "JAZEBEH__CANDOO__API_KEY_FILE": str(api_key_file),
        "JAZEBEH__CANDOO__MAX_MESSAGES_PER_SECOND": "100",
        "JAZEBEH__CANDOO__MAX_REQUESTS_PER_SECOND": "100",
        "JAZEBEH__CANDOO__REQUEST_TIMEOUT_MS": "300",
        "JAZEBEH__CANDOO__RECONCILIATION_DELAY_MS": "100",
        "JAZEBEH__CANDOO__RETRY_BASE_MS": "1", "JAZEBEH__CANDOO__RETRY_MAX_MS": "5",
        "JAZEBEH__CANDOO__FIRST_STATUS_POLL_MINUTES": "1",
        "JAZEBEH__CANDOO__STATUS_POLL_INTERVAL_SECONDS": "1",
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
                                             "scopes": ["messages:send", "messages:read", "account:read"],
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

        def start(role):
            port = free_port()
            role_environment = environment.copy()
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

        delivered = send("delivered", "MOCK_DELIVERED")
        wait_for(delivered, "status", "provider_accepted")
        force_status(delivered)
        wait_for(delivered, "financial_state", "charged")
        assert sql(f"SELECT count(*) FROM finance.journals WHERE message_id = '{delivered}' AND operation = 'settlement'") == "1"
        force_status(delivered)
        time.sleep(3)
        assert sql(f"SELECT count(*) FROM finance.journals WHERE message_id = '{delivered}' AND operation = 'settlement'") == "1"
        assert sql(f"SELECT count(*) FROM provider.status_observations WHERE message_id = '{delivered}'") >= "2"

        failed = send("failed", "MOCK_FAILED")
        wait_for(failed, "status", "provider_accepted")
        force_status(failed)
        wait_for(failed, "financial_state", "refunded", timeout=75)
        assert sql(f"SELECT count(*) FROM finance.journals WHERE message_id = '{failed}' AND operation = 'refund'") == "1"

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

        submit_events = int(sql(f"SELECT count(*) FROM integration.outbox WHERE aggregate_id = '{delivered}' AND event_type = 'message.submit.requested'"))
        attempt_count = sql(f"SELECT count(*) FROM provider.attempts WHERE message_id = '{delivered}'")
        sql(f"UPDATE integration.outbox SET published_at = NULL, dead_lettered_at = NULL, lease_expires_at = NULL "
            f"WHERE aggregate_id = '{delivered}' AND event_type = 'message.submit.requested'")
        time.sleep(3)
        assert sql(f"SELECT count(*) FROM integration.outbox WHERE aggregate_id = '{delivered}' AND event_type = 'message.submit.requested'") == str(submit_events)
        assert sql(f"SELECT count(*) FROM provider.attempts WHERE message_id = '{delivered}'") == attempt_count

        deadline = time.time() + 20
        while time.time() < deadline and sql("SELECT count(*) FROM messaging.inbound_messages") != "2":
            time.sleep(0.2)
        assert sql("SELECT count(*) FROM messaging.inbound_messages") == "2"
        assert sql(f"SELECT count(*) FROM messaging.inbound_messages WHERE tenant_id <> '{tenant}'") == "0"
        balance = admin_json("provider-balance", {})
        assert balance["balance"] == "1000000"
        reconciliation = admin_json("finance-reconcile", {})
        assert reconciliation["healthy"] is True, reconciliation
        print("Kafka outbox/inbox, submission, status, settlement, refund, ambiguity, deduplication, inbound, and balance passed")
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
