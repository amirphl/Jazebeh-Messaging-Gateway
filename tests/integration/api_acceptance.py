#!/usr/bin/env python3
import base64
import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request
import uuid


def run(command, environment=None, expected=0, timeout=45):
    result = subprocess.run(command, capture_output=True, text=True, env=environment, timeout=timeout)
    if result.returncode != expected:
        raise RuntimeError(f"{command[:4]} expected {expected}, got {result.returncode}: {result.stdout} {result.stderr}")
    return result


def request(port, method, path, document=None, key=None, idempotency=None, expected=200,
            extra_headers=None):
    headers = {"Content-Type": "application/json"}
    if extra_headers:
        headers.update(extra_headers)
    if key:
        headers["X-API-Key"] = key
    if idempotency:
        headers["Idempotency-Key"] = idempotency
    data = json.dumps(document).encode() if document is not None else None
    req = urllib.request.Request(f"http://127.0.0.1:{port}{path}", data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(req, timeout=15) as response:
            raw = response.read()
            status, response_headers = response.status, response.headers
    except urllib.error.HTTPError as error:
        raw = error.read()
        status, response_headers = error.code, error.headers
    if status != expected:
        raise RuntimeError(f"{method} {path}: expected {expected}, got {status}: {raw.decode(errors='replace')}")
    try:
        document = json.loads(raw) if raw else None
    except json.JSONDecodeError:
        document = raw.decode()
    return status, document, response_headers


def main():
    binary = str(Path(sys.argv[1]).resolve())
    config = str(Path(sys.argv[2]).resolve())
    migrations = str(Path(sys.argv[3]).resolve())
    database = "jazebeh_api_" + uuid.uuid4().hex
    work = Path(tempfile.mkdtemp(prefix="jazebeh-api-test-"))
    base_env = os.environ.copy()
    base_env.update({
        "JAZEBEH__ROLE": "admin", "JAZEBEH__CONFIG": config,
        "JAZEBEH__DATABASE__HOST": "127.0.0.1", "JAZEBEH__DATABASE__PORT": "15432",
        "JAZEBEH__DATABASE__DATABASE": database,
        "JAZEBEH__DATABASE__MIGRATIONS_PATH": migrations,
        "JAZEBEH__OBSERVABILITY__ENABLED": "false",
    })
    admin = [binary, "--role", "admin", "--config", config]

    def admin_json(command, document, expected=0):
        payload = work / "input.json"
        payload.write_text(json.dumps(document))
        result = run(admin + ["--command", command, "--operator", "api-integration",
                              "--reason", "API acceptance verification", "--input", str(payload)], base_env, expected=expected)
        return json.loads(result.stdout) if expected == 0 else None

    def sql(query):
        return run(["psql", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", "-d", database,
                    "-v", "ON_ERROR_STOP=1", "-Atc", query]).stdout.strip()

    def create_tenant(name, balance):
        tenant = admin_json("tenant-create", {"name": name})["tenant_id"]
        admin_json("provider-bind", {"tenant_id": tenant, "provider_id": "candoo"})
        admin_json("pricing-rule-create", {
            "tenant_id": tenant, "provider_id": "candoo", "encoding": "any", "amount_toman": 25,
            "rule_version": "api-test-v1", "effective_from": "2020-01-01T00:00:00Z",
        })
        admin_json("wallet-top-up", {"tenant_id": tenant, "amount_toman": balance,
                                     "external_reference": name + "-initial", "confirm": True})
        return tenant

    def create_key(tenant, name, scopes):
        return admin_json("api-key-create", {"tenant_id": tenant, "name": name, "scopes": scopes,
                                              "requests_per_second": 1000, "burst": 1000})

    processes = []
    try:
        run(["createdb", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", database])
        run(admin + ["--command", "migrate"], base_env)
        tenant = create_tenant("api-a", 100)
        other = create_tenant("api-b", 1000)
        sender = admin_json("sender-upsert", {"provider_number": "982100009999", "label": "API sender"})
        admin_json("sender-assign", {"tenant_id": tenant, "sender_id": sender["sender_id"]})
        full = create_key(tenant, "full", ["messages:send", "messages:read", "senders:read", "account:read", "reports:read", "inbound:read"])
        send_only = create_key(tenant, "send-only", ["messages:send"])
        other_key = create_key(other, "other", ["messages:read"])["api_key"]
        unpriced = admin_json("tenant-create", {"name": "unpriced-tenant"})["tenant_id"]
        admin_json("provider-bind", {"tenant_id": unpriced, "provider_id": "candoo"})
        unpriced_sender = admin_json("sender-upsert", {"provider_number": "982100008888", "label": "Unpriced sender"})
        admin_json("sender-assign", {"tenant_id": unpriced, "sender_id": unpriced_sender["sender_id"]})
        admin_json("wallet-top-up", {"tenant_id": unpriced, "amount_toman": 1000,
                                     "external_reference": "unpriced-initial", "confirm": True})
        unpriced_key = create_key(unpriced, "unpriced", ["messages:send"])["api_key"]
        api_key = full["api_key"]

        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        api_env = base_env.copy()
        api_env.update({
            "JAZEBEH__ROLE": "api", "JAZEBEH__HTTP__PORT": str(port),
            "JAZEBEH__HTTP__OPENAPI_PATH": str(Path(config).parents[1] / "openapi/openapi-v1.yaml"),
            "JAZEBEH__HTTP__HEALTH_CHECK_INTERVAL_MS": "100",
            "JAZEBEH__KAFKA__BROKERS": "127.0.0.1:19094",
            "JAZEBEH__REDIS__HOST": "127.0.0.1", "JAZEBEH__REDIS__PORT": "16379",
        })

        def start_api(environment=api_env):
            process = subprocess.Popen([binary], env=environment, stdout=subprocess.PIPE,
                                       stderr=subprocess.PIPE, text=True)
            processes.append(process)
            for _ in range(100):
                if process.poll() is not None:
                    raise RuntimeError(f"API exited: {process.communicate()}")
                try:
                    request(port, "GET", "/health/live")
                    return process
                except OSError:
                    time.sleep(0.1)
            raise RuntimeError("API did not become live")

        process = start_api()
        message = {"client_message_id": "api-single-1", "sender_id": sender["sender_id"],
                   "recipient": "+989121234567", "body": "API acceptance test\nsecond line", "message_type": "otp"}
        idem = "api-idempotency-0001"
        for field in ("retry_count", "validity_period_seconds"):
            request(port, "POST", "/v1/messages", dict(message, body="integer regression", delivery_options={field: 4294967296}),
                    api_key, "large-integer-idem", expected=422)
        request(port, "POST", "/v1/messages", dict(message, sender_id=unpriced_sender["sender_id"]),
                unpriced_key, "unpriced-idem-001", expected=422)
        assert sql(f"SELECT count(*) FROM messaging.messages WHERE tenant_id = '{unpriced}'") == "0"
        assert sql(f"SELECT count(*) FROM finance.journals WHERE tenant_id = '{unpriced}' AND operation = 'reservation'") == "0"
        first = request(port, "POST", "/v1/messages", message, api_key, idem, 202)[1]
        replay = request(port, "POST", "/v1/messages", message, api_key, idem, 202)[1]
        assert first == replay
        equivalent = dict(message, recipient="989121234567",
                          delivery_options={"retry_count": 0, "validity_period_seconds": 0})
        assert request(port, "POST", "/v1/messages", equivalent, api_key, idem, 202)[1] == first
        message_id = first["message"]["message_id"]
        request(port, "POST", "/v1/messages", message, api_key,
                "different-idempotency-key", expected=409)
        assert sql(f"SELECT count(*) FROM messaging.idempotency_requests WHERE tenant_id = '{tenant}' "
                   "AND key = 'different-idempotency-key'") == "0"
        concurrent_message = dict(message, client_message_id="api-concurrent-1")
        concurrent_key = "api-concurrent-idem-1"
        concurrent_responses = [None, None]
        concurrent_errors = []

        def concurrent_accept(index):
            try:
                concurrent_responses[index] = request(
                    port, "POST", "/v1/messages", concurrent_message, api_key,
                    concurrent_key, 202)[1]
            except Exception as error:
                concurrent_errors.append(error)

        threads = [threading.Thread(target=concurrent_accept, args=(index,)) for index in range(2)]
        for thread in threads:
            thread.start()
        for thread in threads:
            thread.join(timeout=20)
        assert not concurrent_errors
        assert concurrent_responses[0] == concurrent_responses[1]
        concurrent_id = concurrent_responses[0]["message"]["message_id"]
        assert sql(f"SELECT count(*) FROM messaging.messages WHERE id = '{concurrent_id}'") == "1"
        assert sql(f"SELECT count(*) FROM finance.message_allocations WHERE message_id = '{concurrent_id}'") == "1"
        assert sql(f"SELECT count(*) FROM integration.outbox WHERE aggregate_id = '{concurrent_id}'") == "1"
        assert sql(f"SELECT count(*) FROM finance.journals WHERE tenant_id = '{tenant}' "
                   f"AND operation = 'reservation' AND reference = '{concurrent_key}'") == "1"
        assert sql(f"SELECT count(*) FROM audit.records WHERE tenant_id = '{tenant}' "
                   "AND action = 'message.accept' AND details->>'request_hash' = "
                   f"(SELECT request_hash FROM messaging.idempotency_requests WHERE tenant_id = '{tenant}' "
                   f"AND key = '{concurrent_key}')") == "1"
        changed = dict(message, body="changed")
        request(port, "POST", "/v1/messages", changed, api_key, idem, expected=409)
        request(port, "POST", "/v1/messages", message, api_key, expected=400)
        request(port, "POST", "/v1/messages", message, "invalid-key", "different-idem-001", expected=401)
        request(port, "GET", f"/v1/messages/{message_id}", key=send_only["api_key"], expected=403)
        request(port, "GET", f"/v1/messages/{message_id}", key=other_key, expected=404)
        detail = request(port, "GET", f"/v1/messages/{message_id}", key=api_key)[1]
        assert detail["status"] == "accepted" and detail["reserved_amount_toman"] == 25
        report_from = sql("SELECT integration.rfc3339(clock_timestamp() - interval '1 day')")
        report_to = sql("SELECT integration.rfc3339(clock_timestamp() + interval '1 day')")
        report_range = f"?from={report_from}&to={report_to}"
        report = request(port, "GET", "/v1/reports/messages" + report_range, key=api_key)[1]
        assert {item["message_id"] for item in report["items"]} == {message_id, concurrent_id}
        summary = request(port, "GET", "/v1/reports/summary" + report_range + "&granularity=total", key=api_key)[1]
        assert summary["buckets"][0]["total_messages"] == 2
        sql("INSERT INTO archive.catalog(partition_name, range_start, range_end, target_uri, status) "
            "VALUES ('report-test', clock_timestamp() - interval '1 day', clock_timestamp() + interval '1 day', 'test', 'archived')")
        sql(f"INSERT INTO archive.messages(id, tenant_id, accepted_at, client_message_id, client_reference, sender_id, recipient, body, message_type, status, verification_state, financial_state, provider_id, provider_message_id, reserved_toman, charged_toman, refunded_toman, delivered_at, partition_name) "
            f"SELECT m.id, m.tenant_id, m.accepted_at, r.client_message_id, m.client_reference, m.sender_id, m.recipient, m.body, m.message_type, m.status, m.verification_state, m.financial_state, m.provider_id, m.provider_message_id, m.reserved_toman, m.charged_toman, m.refunded_toman, m.delivered_at, 'report-test' FROM messaging.messages m JOIN messaging.message_registry r ON r.id=m.id WHERE m.id='{message_id}'")
        assert len(request(port, "GET", "/v1/reports/messages" + report_range, key=api_key)[1]["items"]) == 2
        assert request(port, "GET", "/v1/reports/summary" + report_range + "&granularity=total", key=api_key)[1]["buckets"][0]["total_messages"] == 2
        sql("DELETE FROM archive.messages WHERE partition_name = 'report-test'")
        sql("DELETE FROM archive.catalog WHERE partition_name = 'report-test'")
        request(port, "GET", "/v1/inbound-messages", key=api_key)
        request(port, "GET", "/v1/inbound-messages?from=not-a-time", key=api_key, expected=400)
        request(port, "GET", "/v1/reports/summary?from=2020-01-01T00%3A00%3A00Z&to=2030-01-01T00%3A00%3A00Z&granularity=total", key=api_key, expected=400)
        balance = request(port, "GET", "/v1/account/balance", key=api_key)[1]
        assert balance["available_amount_toman"] == 50 and balance["reserved_amount_toman"] == 50
        assert "T" in balance["as_of"] and balance["as_of"].endswith("Z")
        unauthorized = request(port, "GET", "/v1/account/balance", key="invalid", expected=401)
        assert unauthorized[2]["Content-Type"].startswith("application/problem+json")
        assert unauthorized[2]["X-Request-Id"]
        oversized = request(port, "POST", "/v1/messages", dict(message, body="x" * 1048577),
                            api_key, "oversized-idem-001", expected=413)
        assert oversized[1] is None

        batch = {"messages": [
            dict(message, client_message_id="api-batch-1"),
            dict(message, client_message_id="api-batch-2"),
        ]}
        accepted_batch = request(port, "POST", "/v1/messages/batch", batch, api_key,
                                 "api-batch-idem-001", 202)[1]
        assert accepted_batch["accepted_count"] == 2
        batch_key = "api-batch-idem-001"
        assert json.loads(sql(f"SELECT response::text FROM messaging.idempotency_requests "
                              f"WHERE tenant_id = '{tenant}' AND key = '{batch_key}'")) == accepted_batch
        assert sql(f"SELECT reserved_delta_toman FROM finance.journals WHERE tenant_id = '{tenant}' "
                   f"AND operation = 'reservation' AND reference = '{batch_key}'") == "50"
        assert sql(f"SELECT count(*) || '/' || sum(a.amount_toman) FROM finance.message_allocations a "
                   f"JOIN finance.journals j ON j.id = a.reservation_journal_id "
                   f"WHERE j.tenant_id = '{tenant}' AND j.reference = '{batch_key}'") == "2/50"
        assert sql(f"SELECT count(*) FROM integration.outbox o JOIN finance.message_allocations a "
                   f"ON o.aggregate_id = a.message_id JOIN finance.journals j "
                   f"ON j.id = a.reservation_journal_id WHERE j.tenant_id = '{tenant}' "
                   f"AND j.reference = '{batch_key}' AND o.event_type = 'message.submit.requested'") == "2"
        assert sql(f"SELECT count(*) FROM audit.records WHERE tenant_id = '{tenant}' "
                   "AND action = 'message.batch.accept' AND details->>'request_hash' = "
                   f"(SELECT request_hash FROM messaging.idempotency_requests WHERE tenant_id = '{tenant}' "
                   f"AND key = '{batch_key}')") == "1"
        request(port, "POST", "/v1/messages/batch", {"messages": [message] * 1001}, api_key,
                "oversized-batch-idem", expected=422)
        assert sql(f"SELECT count(*) FROM messaging.idempotency_requests WHERE tenant_id = '{tenant}' "
                   "AND key = 'oversized-batch-idem'") == "0"
        underfunded = {"messages": [dict(message, client_message_id="underfunded-1"),
                                     dict(message, client_message_id="underfunded-2")]}
        request(port, "POST", "/v1/messages/batch", underfunded, api_key,
                "underfunded-idem-01", expected=402)
        invalid_batch = {"messages": [dict(message, client_message_id="atomic-valid"),
                                       dict(message, client_message_id="atomic-invalid", sender_id="unassigned")]}
        request(port, "POST", "/v1/messages/batch", invalid_batch, api_key,
                "invalid-batch-idem1", expected=403)
        for rejected_key in ("underfunded-idem-01", "invalid-batch-idem1"):
            assert sql(f"SELECT count(*) FROM messaging.idempotency_requests WHERE tenant_id = '{tenant}' "
                       f"AND key = '{rejected_key}'") == "0"
            assert sql(f"SELECT count(*) FROM finance.journals WHERE tenant_id = '{tenant}' "
                       f"AND operation = 'reservation' AND reference = '{rejected_key}'") == "0"
        assert sql(f"SELECT count(*) FROM messaging.message_registry WHERE tenant_id = '{tenant}' "
                   "AND client_message_id IN ('underfunded-1', 'underfunded-2', "
                   "'atomic-valid', 'atomic-invalid')") == "0"
        balance = request(port, "GET", "/v1/account/balance", key=api_key)[1]
        assert balance["available_amount_toman"] == 0 and balance["reserved_amount_toman"] == 100
        lookup = request(port, "POST", "/v1/messages/lookup", {"client_message_ids": ["api-single-1", "atomic-valid"]},
                         key=api_key)[1]
        assert len(lookup["items"]) == 1
        ledger = request(port, "GET", "/v1/account/ledger?limit=2", key=api_key)[1]
        assert len(ledger["items"]) == 2 and ledger["next_cursor"]
        if ledger["next_cursor"]:
            request(port, "GET", "/v1/account/ledger?limit=2&cursor=" + ledger["next_cursor"], key=api_key)
        malformed_cursor = base64.urlsafe_b64encode(json.dumps({
            "created_at": "2026-01-01T00:00:00Z", "entry_id": "not-a-uuid",
        }).encode()).decode().rstrip("=")
        request(port, "GET", "/v1/account/ledger?cursor=" + malformed_cursor,
                key=api_key, expected=400)
        malformed_cursor = base64.urlsafe_b64encode(json.dumps({
            "created_at": "not-a-timestamp", "entry_id": str(uuid.uuid4()),
        }).encode()).decode().rstrip("=")
        request(port, "GET", "/v1/account/ledger?cursor=" + malformed_cursor,
                key=api_key, expected=400)
        served_openapi = request(port, "GET", "/openapi-v1.yaml")[1]
        canonical_openapi = Path(config).parents[1] / "openapi/openapi-v1.yaml"
        assert served_openapi == canonical_openapi.read_text()
        swagger = request(port, "GET", "/docs")[1]
        assert "url:'/openapi-v1.yaml'" in swagger

        snapshot_before = sql(f"SELECT pricing_rule_version || '/' || reserved_toman || '/' || pricing_breakdown::text FROM messaging.messages WHERE id = '{message_id}'")
        mutation = subprocess.run(["psql", "-q", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", "-d", database,
                                   "-v", "ON_ERROR_STOP=1", "-c", f"UPDATE messaging.messages SET reserved_toman = reserved_toman + 1 WHERE id = '{message_id}'"], capture_output=True)
        assert mutation.returncode != 0, "accepted price snapshot was mutable"
        sql(f"UPDATE finance.pricing_rules SET amount_per_segment_toman = 30, rule_version = 'api-test-v2', breakdown = '{{\"revision\":2}}' WHERE tenant_id = '{tenant}'")
        snapshot_after = sql(f"SELECT pricing_rule_version || '/' || reserved_toman || '/' || pricing_breakdown::text FROM messaging.messages WHERE id = '{message_id}'")
        assert snapshot_after == snapshot_before == "api-test-v1/25/{}"
        request(port, "POST", "/v1/messages", dict(message, client_message_id="api-repriced-1"),
                api_key, "api-repriced-idem-001", expected=402)
        assert sql(f"SELECT count(*) FROM messaging.message_registry WHERE tenant_id = '{tenant}' AND client_message_id = 'api-repriced-1'") == "0"

        admin_json("wallet-top-up", {"tenant_id": tenant, "amount_toman": 100,
                                     "external_reference": "lost-response-top-up", "confirm": True})
        lost_message = dict(message, client_message_id="api-lost-response")
        lost_key = "api-lost-response-idem"
        encoded = json.dumps(lost_message).encode()
        raw_request = (
            f"POST /v1/messages HTTP/1.1\r\nHost: 127.0.0.1:{port}\r\n"
            f"Content-Type: application/json\r\nX-API-Key: {api_key}\r\n"
            f"Idempotency-Key: {lost_key}\r\nContent-Length: {len(encoded)}\r\n"
            "Connection: close\r\n\r\n"
        ).encode() + encoded
        with socket.create_connection(("127.0.0.1", port), timeout=5) as lost_socket:
            lost_socket.sendall(raw_request)
            deadline = time.time() + 15
            while time.time() < deadline:
                committed = sql(f"SELECT response IS NOT NULL FROM messaging.idempotency_requests "
                                f"WHERE tenant_id = '{tenant}' AND key = '{lost_key}'")
                if committed == "t":
                    break
                time.sleep(0.05)
            else:
                raise RuntimeError("acceptance did not commit its original response")
            stored_response = json.loads(sql(
                f"SELECT response::text FROM messaging.idempotency_requests "
                f"WHERE tenant_id = '{tenant}' AND key = '{lost_key}'"))
            process.kill()
            process.wait(timeout=5)
            processes.remove(process)
        process = start_api()
        after_crash = request(port, "POST", "/v1/messages", message, api_key, idem, 202)[1]
        assert after_crash == first
        lost_replay = request(port, "POST", "/v1/messages", lost_message, api_key, lost_key, 202)[1]
        assert lost_replay == stored_response
        lost_id = stored_response["message"]["message_id"]
        assert sql(f"SELECT count(*) FROM messaging.messages WHERE id = '{lost_id}'") == "1"
        assert sql(f"SELECT count(*) FROM integration.outbox WHERE aggregate_id = '{lost_id}'") == "1"
        assert sql(f"SELECT count(*) FROM finance.message_allocations WHERE message_id = '{lost_id}'") == "1"
        assert sql(f"SELECT count(*) FROM finance.journals WHERE tenant_id = '{tenant}' "
                   f"AND operation = 'reservation' AND reference = '{lost_key}'") == "1"
        assert sql(f"SELECT count(*) FROM audit.records WHERE tenant_id = '{tenant}' "
                   "AND action = 'message.accept' AND details->>'request_hash' = "
                   f"(SELECT request_hash FROM messaging.idempotency_requests WHERE tenant_id = '{tenant}' "
                   f"AND key = '{lost_key}')") == "1"
        assert sql("SELECT count(*) FROM provider.attempts") == "0"
        balance = request(port, "GET", "/v1/account/balance", key=api_key)[1]

        lock = subprocess.Popen(["psql", "-qAt", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app",
                                 "-d", database, "-v", "ON_ERROR_STOP=1"], stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        lock.stdin.write("BEGIN;\n")
        lock.stdin.write(f"SELECT available_toman FROM finance.wallets WHERE tenant_id = '{tenant}' FOR UPDATE;\n")
        lock.stdin.flush()
        interrupted_result = []

        def interrupted_acceptance():
            try:
                request(port, "POST", "/v1/messages", dict(message, client_message_id="api-before-commit"),
                        api_key, "before-commit-idem", 202)
            except Exception as error:
                interrupted_result.append(error)

        blocked_request = threading.Thread(target=interrupted_acceptance)
        blocked_request.start()
        deadline = time.time() + 15
        while time.time() < deadline:
            waiting = sql("SELECT count(*) FROM pg_stat_activity WHERE datname = current_database() "
                          "AND wait_event_type = 'Lock' AND query LIKE 'SELECT finance.post_journal%'")
            if waiting != "0":
                break
            time.sleep(0.1)
        else:
            raise RuntimeError("acceptance did not reach the locked wallet operation")
        process.kill()
        process.wait(timeout=5)
        processes.remove(process)
        lock.stdin.write("ROLLBACK;\n\\q\n")
        lock.stdin.flush()
        lock.communicate(timeout=5)
        blocked_request.join(timeout=5)
        assert interrupted_result
        assert sql(f"SELECT count(*) FROM messaging.message_registry WHERE tenant_id = '{tenant}' AND client_message_id = 'api-before-commit'") == "0"
        assert sql(f"SELECT count(*) FROM messaging.idempotency_requests WHERE tenant_id = '{tenant}' AND key = 'before-commit-idem'") == "0"
        assert sql(f"SELECT count(*) FROM finance.journals WHERE tenant_id = '{tenant}' AND operation = 'reservation' AND reference = 'before-commit-idem'") == "0"
        assert sql("SELECT count(*) FROM integration.outbox") == "5"
        process = start_api()

        # Rotate one credential while a second credential for the tenant remains live.
        listing = admin_json("api-key-list", {"tenant_id": tenant})["items"]
        old = next(item for item in listing if item["api_key_id"] == full["api_key_id"])
        assert isinstance(old["last_used_at"], str)
        assert set(old["scopes"]) == {"messages:send", "messages:read", "senders:read", "account:read", "reports:read", "inbound:read"}
        rotated = admin_json("api-key-rotate", {"api_key_id": old["api_key_id"], "prefix": old["prefix"]})
        request(port, "GET", "/v1/account/balance", key=api_key, expected=401)
        api_key = rotated["api_key"]
        after_rotation = request(port, "GET", "/v1/account/balance", key=api_key)[1]
        assert after_rotation["available_amount_toman"] == balance["available_amount_toman"]
        assert after_rotation["reserved_amount_toman"] == balance["reserved_amount_toman"]
        admin_json("api-key-rotate", {"api_key_id": old["api_key_id"], "prefix": old["prefix"]}, expected=2)
        request(port, "GET", "/v1/account/balance", key=send_only["api_key"], expected=403)
        scoped = admin_json("api-key-create", {"tenant_id": other, "name": "limited", "scopes": ["senders:read","account:read"],
                                               "expires_at": "2099-01-01T00:00:00Z"})
        rotated_scoped = admin_json("api-key-rotate", {"api_key_id": scoped["api_key_id"], "prefix": scoped["api_key"][:16]})
        limited = rotated_scoped["api_key"]
        assert request(port, "GET", "/v1/senders", key=limited)[1]["items"] == []
        assert request(port, "GET", "/v1/account/balance", key=limited)[1]["available_amount_toman"] == 1000
        request(port, "GET", f"/v1/messages/{message_id}", key=limited, expected=403)
        scoped_listing = admin_json("api-key-list", {"tenant_id": other})["items"]
        assert next(k for k in scoped_listing if k["api_key_id"] == scoped["api_key_id"])["expires_at"].startswith("2099-01-01")
        admin_json("api-key-revoke", {"api_key_id": scoped["api_key_id"]})
        request(port, "GET", "/v1/senders", key=limited, expected=401)
        expired = admin_json("api-key-create", {"tenant_id": other, "name": "expired",
                             "scopes": ["senders:read"], "expires_at": "2000-01-01T00:00:00Z"})
        request(port, "GET", "/v1/senders", key=expired["api_key"], expected=401)
        admin_json("api-key-rotate", {"api_key_id": expired["api_key_id"], "prefix": expired["api_key"][:16]}, expected=2)
        admin_json("tenant-disable", {"tenant_id": other})
        request(port, "GET", f"/v1/messages/{message_id}", key=other_key, expected=401)

        second_account_key = create_key(tenant, "second-account", ["account:read"])["api_key"]
        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            second_port = sock.getsockname()[1]
        second_env = dict(api_env, JAZEBEH__HTTP__PORT=str(second_port))
        second_process = start_api(second_env)
        admin_json("rate-limit-configure", {"api_key_id": full["api_key_id"],
                                             "requests_per_second": 1, "burst": 1})
        time.sleep(1.1)
        first_limited = request(port, "GET", "/v1/account/balance", key=api_key)
        assert first_limited[2]["X-RateLimit-Limit"] == "1"
        assert first_limited[2]["X-RateLimit-Remaining"] == "0"
        cross_process = request(second_port, "GET", "/v1/account/balance", key=api_key, expected=429)
        assert cross_process[2]["Retry-After"] == "1", dict(cross_process[2])
        assert cross_process[2]["X-RateLimit-Limit"] == "1"
        assert cross_process[2]["X-RateLimit-Remaining"] == "0"

        admin_json("rate-limit-configure", {"api_key_id": full["api_key_id"],
                                             "requests_per_second": 1000, "burst": 1000})
        admin_json("rate-limit-configure", {"requests_per_second": 1, "burst": 1})
        time.sleep(1.1)
        request(port, "GET", "/v1/account/balance", key=api_key,
                extra_headers={"X-Forwarded-For": "203.0.113.10"})
        request(second_port, "GET", "/v1/account/balance", key=second_account_key, expected=429,
                extra_headers={"X-Forwarded-For": "203.0.113.20"})
        time.sleep(1.1)
        request(port, "GET", "/v1/account/balance", key="invalid", expected=401)
        request(second_port, "GET", "/v1/account/balance", key="invalid", expected=429)

        for running in (process, second_process):
            running.send_signal(signal.SIGTERM)
            running.communicate(timeout=10)
            processes.remove(running)
        api_env["JAZEBEH__HTTP__TRUSTED_PROXIES"] = "127.0.0.1"
        second_env["JAZEBEH__HTTP__TRUSTED_PROXIES"] = "127.0.0.1"
        process = start_api()
        second_process = start_api(second_env)
        time.sleep(1.1)
        request(port, "GET", "/v1/account/balance", key=api_key,
                extra_headers={"X-Forwarded-For": "203.0.113.10"})
        request(second_port, "GET", "/v1/account/balance", key=second_account_key,
                extra_headers={"X-Forwarded-For": "203.0.113.20"})
        request(second_port, "GET", "/v1/account/balance", key=second_account_key, expected=429,
                extra_headers={"X-Forwarded-For": "203.0.113.10"})
        time.sleep(1.1)
        request(port, "GET", "/v1/account/balance", key=api_key,
                extra_headers={"X-Forwarded-For": "198.51.100.1, 203.0.113.30"})
        request(second_port, "GET", "/v1/account/balance", key=second_account_key, expected=429,
                extra_headers={"X-Forwarded-For": "198.51.100.2, 203.0.113.30"})
        second_process.send_signal(signal.SIGTERM)
        second_process.communicate(timeout=10)
        processes.remove(second_process)
        admin_json("rate-limit-configure", {"requests_per_second": 1000, "burst": 1000})

        process.send_signal(signal.SIGTERM)
        process.communicate(timeout=10)
        processes.remove(process)
        down_env = api_env.copy()
        down_env["JAZEBEH__REDIS__PORT"] = "1"
        down = start_api(down_env)
        unavailable = request(port, "GET", "/v1/account/balance", key=api_key, expected=503)
        assert unavailable[1]["code"] == "rate_limiter_unavailable"
        assert unavailable[2]["Retry-After"] == "1"
        assert unavailable[2]["Content-Type"].startswith("application/problem+json")
        down.send_signal(signal.SIGTERM)
        down.communicate(timeout=10)
        processes.remove(down)

        start_api(dict(api_env, JAZEBEH__DATABASE__DATABASE=database + "_absent"))
        snapshot = request(port, "GET", "/internal/runtime/sample", expected=503)[1]
        assert {item["name"]: item["status"] for item in snapshot["dependencies"]} == {
            "postgresql": "fail", "redis": "pass", "kafka": "pass", "admission": "fail",
        }
        request(port, "GET", "/health/live")
        for running in list(processes):
            running.send_signal(signal.SIGTERM)
            stdout, stderr = running.communicate(timeout=10)
            if running.returncode != 0:
                raise RuntimeError(f"API shutdown failed: {stdout} {stderr}")
            assert "API acceptance test" not in stdout and "989121234567" not in stdout
            processes.remove(running)
        print("API authentication, acceptance, atomicity, replay, crash persistence, isolation, limits, and docs passed")
    finally:
        for process in processes:
            process.kill()
            process.communicate()
        run(["dropdb", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", "--if-exists", "--force", database])
        import shutil
        shutil.rmtree(work, ignore_errors=True)


if __name__ == "__main__":
    main()
