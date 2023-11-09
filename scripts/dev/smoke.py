#!/usr/bin/env python3
import argparse
import json
import urllib.error
import urllib.request

ROLES = {
    "api": 8080,
    "outbox-relay": 8081,
    "submit-worker": 8082,
    "status-worker": 8083,
    "inbound-sync-worker": 8084,
    "refund-worker": 8085,
    "admin": 8086,
}


def get(port, path, expected):
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{port}{path}", timeout=15) as response:
            status = response.status
            document = json.load(response)
    except urllib.error.HTTPError as error:
        status = error.code
        document = json.load(error)
    if status != expected:
        raise RuntimeError(f"{port}{path}: expected HTTP {expected}, got {status}: {document}")
    return document


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--expect-unhealthy", action="store_true")
    args = parser.parse_args()
    expected_ready = 503 if args.expect_unhealthy else 200
    for role, port in ROLES.items():
        get(port, "/health/live", 200)
        get(port, "/version", 200)
        get(port, "/health/ready", expected_ready)
        print(f"{role}: live and readiness checks passed")
    sample = get(8080, "/internal/runtime/sample", expected_ready)
    if len(sample.get("trace_id", "")) != 32:
        raise RuntimeError("sample response did not include a valid trace ID")
    print("sample request returned a trace ID")


if __name__ == "__main__":
    main()
