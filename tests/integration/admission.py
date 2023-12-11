#!/usr/bin/env python3
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
import uuid

from api_acceptance import request, run


def main():
    binary = str(Path(sys.argv[1]).resolve())
    config = str(Path(sys.argv[2]).resolve())
    migrations = str(Path(sys.argv[3]).resolve())
    database = "jazebeh_admission_" + uuid.uuid4().hex
    work = Path(tempfile.mkdtemp(prefix="jazebeh-admission-test-"))
    base_env = os.environ.copy()
    base_env.update({
        "JAZEBEH__ROLE": "admin", "JAZEBEH__CONFIG": config,
        "JAZEBEH__DATABASE__HOST": "127.0.0.1", "JAZEBEH__DATABASE__PORT": "15432",
        "JAZEBEH__DATABASE__DATABASE": database,
        "JAZEBEH__DATABASE__MIGRATIONS_PATH": migrations,
        "JAZEBEH__OBSERVABILITY__ENABLED": "false",
    })
    admin = [binary, "--role", "admin", "--config", config]
    api = None

    def admin_json(command, document):
        payload = work / "input.json"
        payload.write_text(json.dumps(document))
        result = run(admin + ["--command", command, "--operator", "admission-integration",
                              "--reason", "backpressure verification", "--input", str(payload)],
                     base_env)
        return json.loads(result.stdout)

    def sql(query):
        return run(["psql", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", "-d", database,
                    "-v", "ON_ERROR_STOP=1", "-Atc", query]).stdout.strip()

    try:
        run(["createdb", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app", database])
        admin_json("migrate", {})
        tenant = admin_json("tenant-create", {"name": "admission-tenant"})["tenant_id"]
        sender = admin_json("sender-upsert", {"provider_number": "982100009999",
                                              "label": "admission-sender"})["sender_id"]
        admin_json("sender-assign", {"tenant_id": tenant, "sender_id": sender})
        admin_json("provider-bind", {"tenant_id": tenant, "provider_id": "candoo"})
        admin_json("pricing-rule-create", {"tenant_id": tenant, "provider_id": "candoo",
                                           "encoding": "any", "amount_toman": 25,
                                           "rule_version": "admission-v1",
                                           "effective_from": "2020-01-01T00:00:00Z"})
        admin_json("wallet-top-up", {"tenant_id": tenant, "amount_toman": 100000,
                                     "external_reference": "admission-topup", "confirm": True})
        key = admin_json("api-key-create", {"tenant_id": tenant, "name": "admission-key",
                                            "scopes": ["messages:send", "messages:read"],
                                            "requests_per_second": 1000,
                                            "burst": 1000})["api_key"]

        with socket.socket() as sock:
            sock.bind(("127.0.0.1", 0))
            port = sock.getsockname()[1]
        api_env = base_env.copy()
        api_env.update({
            "JAZEBEH__ROLE": "api", "JAZEBEH__HTTP__PORT": str(port),
            "JAZEBEH__HTTP__HEALTH_CHECK_INTERVAL_MS": "100",
            "JAZEBEH__HTTP__OPENAPI_PATH": str(Path(config).parents[1] / "openapi/openapi-v1.yaml"),
            "JAZEBEH__KAFKA__BROKERS": "127.0.0.1:19094",
            "JAZEBEH__REDIS__HOST": "127.0.0.1", "JAZEBEH__REDIS__PORT": "16379",
            "JAZEBEH__ADMISSION__MAX_PENDING_MESSAGES": "2",
            "JAZEBEH__ADMISSION__MAX_PENDING_AGE_SECONDS": "3600",
            "JAZEBEH__ADMISSION__MAX_OUTBOX_BACKLOG": "1000",
        })
        api = subprocess.Popen([binary], env=api_env, stdout=subprocess.PIPE,
                               stderr=subprocess.PIPE, text=True)
        for _ in range(100):
            if api.poll() is not None:
                raise RuntimeError(f"API exited: {api.communicate()}")
            try:
                request(port, "GET", "/health/ready")
                break
            except (OSError, RuntimeError):
                time.sleep(0.1)
        else:
            raise RuntimeError("API did not become ready")

        def document(client_id):
            return {"client_message_id": client_id, "sender_id": sender,
                    "recipient": "989121234567", "body": "admission backpressure",
                    "message_type": "standard"}

        _, first, _ = request(port, "POST", "/v1/messages", document("admission-1"), key,
                              "admission-idem-1", 202)
        request(port, "POST", "/v1/messages", document("admission-2"), key,
                "admission-idem-2", 202)

        # Wait for admission to close while the API remains ready for reads.
        deadline = time.time() + 20
        while time.time() < deadline:
            try:
                _, health, _ = request(port, "GET", "/health/ready")
                if any(dep["name"] == "admission" and dep["detail"] == "max_pending_messages"
                       for dep in health["dependencies"]):
                    break
                time.sleep(0.1)
            except RuntimeError:
                time.sleep(0.1)
        else:
            raise RuntimeError("admission did not report the pending limit")

        _, replay, _ = request(port, "POST", "/v1/messages", document("admission-1"), key,
                               "admission-idem-1", 202)
        assert replay == first
        request(port, "POST", "/v1/messages/lookup",
                {"client_message_ids": ["admission-1"]}, key)

        # A third message must be rejected by backpressure without durable writes.
        rejected = request(port, "POST", "/v1/messages", document("admission-3"), key,
                           "admission-idem-3", 503)
        assert rejected[1]["code"] == "admission_closed", rejected
        assert sql("SELECT count(*) FROM messaging.message_registry "
                   "WHERE client_message_id = 'admission-3'") == "0"
        assert sql("SELECT count(*) FROM messaging.idempotency_requests "
                   "WHERE key = 'admission-idem-3'") == "0"
        assert sql("SELECT count(*) FROM integration.outbox") == "2"

        # The pending limit also gates batch acceptance.
        request(port, "POST", "/v1/messages/batch",
                {"messages": [document("admission-4")]}, key, "admission-idem-4", 503)
        assert sql("SELECT count(*) FROM messaging.message_registry "
                   "WHERE client_message_id = 'admission-4'") == "0"
        print("backpressure admission check passed")
    finally:
        if api is not None:
            if api.poll() is None:
                api.terminate()
            api.communicate(timeout=20)
        run(["dropdb", "-h", "127.0.0.1", "-p", "15432", "-U", "jazebeh_app",
             "--if-exists", "--force", database])


if __name__ == "__main__":
    main()
