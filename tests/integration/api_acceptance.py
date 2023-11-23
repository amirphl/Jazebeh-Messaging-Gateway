#!/usr/bin/env python3
import json
import os
from pathlib import Path
import signal
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import uuid


def run(command, environment=None, expected=0, timeout=45):
    result = subprocess.run(command, capture_output=True, text=True, env=environment, timeout=timeout)
    if result.returncode != expected:
        raise RuntimeError(f"{command[:4]} expected {expected}, got {result.returncode}: {result.stdout} {result.stderr}")
    return result


def request(port, method, path, document=None, key=None, idempotency=None, expected=200):
    headers = {"Content-Type": "application/json"}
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
        raise RuntimeError(f"{method} {path}: expected {expected}, got {status}")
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
        full = create_key(tenant, "full", ["messages:send", "messages:read", "senders:read", "account:read"])
        send_only = create_key(tenant, "send-only", ["messages:send"])
        other_key = create_key(other, "other", ["messages:read"])["api_key"]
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
                   "recipient": "+989121234567", "body": "API acceptance test", "message_type": "otp"}
        idem = "api-idempotency-0001"
        first = request(port, "POST", "/v1/messages", message, api_key, idem, 202)[1]
        replay = request(port, "POST", "/v1/messages", message, api_key, idem, 202)[1]
        assert first == replay
        message_id = first["message"]["message_id"]
        changed = dict(message, body="changed")
        request(port, "POST", "/v1/messages", changed, api_key, idem, expected=409)
        request(port, "POST", "/v1/messages", message, api_key, expected=400)
        request(port, "POST", "/v1/messages", message, "invalid-key", "different-idem-001", expected=401)
        request(port, "GET", f"/v1/messages/{message_id}", key=send_only["api_key"], expected=403)
        request(port, "GET", f"/v1/messages/{message_id}", key=other_key, expected=404)
        detail = request(port, "GET", f"/v1/messages/{message_id}", key=api_key)[1]
        assert detail["status"] == "accepted" and detail["reserved_amount_toman"] == 25
        balance = request(port, "GET", "/v1/account/balance", key=api_key)[1]
        assert balance["available_amount_toman"] == 75 and balance["reserved_amount_toman"] == 25

        batch = {"messages": [
            dict(message, client_message_id="api-batch-1"),
            dict(message, client_message_id="api-batch-2"),
        ]}
        accepted_batch = request(port, "POST", "/v1/messages/batch", batch, api_key,
                                 "api-batch-idem-001", 202)[1]
        assert accepted_batch["accepted_count"] == 2
        underfunded = {"messages": [dict(message, client_message_id="underfunded-1"),
                                     dict(message, client_message_id="underfunded-2")]}
        request(port, "POST", "/v1/messages/batch", underfunded, api_key,
                "underfunded-idem-01", expected=402)
        invalid_batch = {"messages": [dict(message, client_message_id="atomic-valid"),
                                       dict(message, client_message_id="atomic-invalid", sender_id="unassigned")]}
        request(port, "POST", "/v1/messages/batch", invalid_batch, api_key,
                "invalid-batch-idem1", expected=403)
        balance = request(port, "GET", "/v1/account/balance", key=api_key)[1]
        assert balance["available_amount_toman"] == 25 and balance["reserved_amount_toman"] == 75
        lookup = request(port, "POST", "/v1/messages/lookup", {"client_message_ids": ["api-single-1", "atomic-valid"]},
                         key=api_key)[1]
        assert len(lookup["items"]) == 1
        ledger = request(port, "GET", "/v1/account/ledger?limit=2", key=api_key)[1]
        assert len(ledger["items"]) == 2 and ledger["next_cursor"]
        if ledger["next_cursor"]:
            request(port, "GET", "/v1/account/ledger?limit=2&cursor=" + ledger["next_cursor"], key=api_key)
        request(port, "GET", "/openapi-v1.yaml")
        request(port, "GET", "/docs")

        process.kill()
        process.wait(timeout=5)
        processes.remove(process)
        process = start_api()
        after_crash = request(port, "POST", "/v1/messages", message, api_key, idem, 202)[1]
        assert after_crash == first

        # Rotate one credential while a second credential for the tenant remains live.
        listing = admin_json("api-key-list", {"tenant_id": tenant})["items"]
        old = next(item for item in listing if item["api_key_id"] == full["api_key_id"])
        assert isinstance(old["last_used_at"], str)
        assert set(old["scopes"]) == {"messages:send", "messages:read", "senders:read", "account:read"}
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

        admin_json("rate-limit-configure", {"api_key_id": full["api_key_id"],
                                             "requests_per_second": 1, "burst": 1})
        time.sleep(1.1)
        request(port, "GET", "/v1/account/balance", key=api_key)
        request(port, "GET", "/v1/account/balance", key=api_key, expected=429)

        process.send_signal(signal.SIGTERM)
        process.communicate(timeout=10)
        processes.remove(process)
        down_env = api_env.copy()
        down_env["JAZEBEH__REDIS__PORT"] = "1"
        down = start_api(down_env)
        request(port, "GET", "/v1/account/balance", key=api_key, expected=503)
        down.send_signal(signal.SIGTERM)
        down.communicate(timeout=10)
        processes.remove(down)

        start_api(dict(api_env, JAZEBEH__DATABASE__DATABASE=database + "_absent"))
        snapshot = request(port, "GET", "/internal/runtime/sample", expected=503)[1]
        assert {item["name"]: item["status"] for item in snapshot["dependencies"]} == {
            "postgresql": "fail", "redis": "pass", "kafka": "pass",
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
