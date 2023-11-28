#!/usr/bin/env python3
import json
import os
import signal
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request

ROLES = ["api", "outbox-relay", "submit-worker", "status-worker", "inbound-sync-worker", "refund-worker", "admin"]


def request(port, path, headers=None, expected=200):
    req = urllib.request.Request(f"http://127.0.0.1:{port}{path}", headers=headers or {})
    try:
        with urllib.request.urlopen(req, timeout=15) as response:
            status = response.status
            document = json.load(response)
    except urllib.error.HTTPError as error:
        status = error.code
        document = json.load(error)
    if status != expected:
        raise RuntimeError(f"{path}: expected {expected}, got {status}: {document}")
    return document


def request_with_control_character_id(port):
    with socket.create_connection(("127.0.0.1", port), timeout=15) as connection:
        connection.sendall(
            b"GET /v1/senders HTTP/1.1\r\nHost: 127.0.0.1\r\n"
            b"X-Request-Id: invalid\x01identifier\r\nConnection: close\r\n\r\n"
        )
        response = b""
        while chunk := connection.recv(4096):
            response += chunk
    status = int(response.split(b" ", 2)[1])
    if status != 503:
        raise RuntimeError(f"control-character request ID: expected 503 while dependencies are unavailable, got {status}: {response!r}")


def wait_live(process, port):
    for _ in range(60):
        if process.poll() is not None:
            raise RuntimeError(f"role exited early with {process.returncode}")
        try:
            request(port, "/health/live")
            return
        except (OSError, RuntimeError):
            time.sleep(0.1)
    raise RuntimeError("role did not become live")


def main():
    binary, config = sys.argv[1:3]
    for index, role in enumerate(ROLES):
        port = 9100 + index
        environment = os.environ.copy()
        environment.update({
            "JAZEBEH__ROLE": role,
            "JAZEBEH__CONFIG": config,
            "JAZEBEH__HTTP__PORT": str(port),
            "JAZEBEH__HTTP__HEALTH_CHECK_INTERVAL_MS": "100",
            "JAZEBEH__DATABASE__HOST": "127.0.0.1",
            "JAZEBEH__DATABASE__PORT": "1",
            "JAZEBEH__KAFKA__BROKERS": "127.0.0.1:1",
            "JAZEBEH__KAFKA__CONNECT_TIMEOUT_MS": "100",
            "JAZEBEH__REDIS__HOST": "127.0.0.1",
            "JAZEBEH__REDIS__PORT": "1",
            "JAZEBEH__OBSERVABILITY__ENABLED": "false",
        })
        process = subprocess.Popen([binary], env=environment, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        try:
            wait_live(process, port)
            request(port, "/health/ready", expected=503)
            version = request(port, "/version")
            if version["version"] != "0.2.0":
                raise RuntimeError(f"unexpected version: {version}")
            if role == "api":
                request_with_control_character_id(port)
                sample = request(
                    port,
                    "/internal/runtime/sample",
                    headers={"X-Request-Id": "integration-request", "X-Correlation-Id": "integration-correlation",
                             "traceparent": "00-0123456789abcdef0123456789abcdef-0123456789abcdef-01"},
                    expected=503,
                )
                if sample["request_id"] != "integration-request" or sample["trace_id"] != "0123456789abcdef0123456789abcdef":
                    raise RuntimeError(f"invalid sample context: {sample}")
        finally:
            process.send_signal(signal.SIGTERM)
            try:
                stdout, stderr = process.communicate(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                stdout, stderr = process.communicate(timeout=2)
                raise RuntimeError(f"{role} did not drain on SIGTERM: {stdout} {stderr}")
        if process.returncode != 0:
            raise RuntimeError(f"{role} exited {process.returncode}: {stdout} {stderr}")
        events = [json.loads(line) for line in stdout.splitlines() if line]
        if any("api_key" in event for event in events) or "989121234567" in stdout:
            raise RuntimeError("unsafe log content")
        if role == "api":
            sample_events = [event for event in events if event.get("request_id") == "integration-request"]
            if len(sample_events) < 4 or any(event.get("trace_id") != sample["trace_id"] for event in sample_events):
                raise RuntimeError("sample logs do not share the response trace ID")
            stages = {event.get("stage") for event in sample_events}
            if not {"controller", "application"}.issubset(stages):
                raise RuntimeError("sample did not log controller and application stages")
        print(f"{role}: independent startup, readiness failure, and graceful shutdown passed")


if __name__ == "__main__":
    main()
