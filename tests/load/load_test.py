#!/usr/bin/env python3
"""Load generator for the gateway message-acceptance endpoint.

Drives POST /v1/messages (or /v1/messages/batch) at a target rate and reports
latency percentiles, the achieved acceptance rate, and rejection/error counts.
Standard library only. This is a certification harness for Phase 12; it does not
substitute for the production metrics exported through OpenTelemetry, which
should be consulted for DB/queue/Kafka/Redis backpressure during a run.
"""
import argparse
import json
import socket
import sys
import threading
import time
import urllib.error
import urllib.request
import uuid
from concurrent.futures import ThreadPoolExecutor


def percentiles(values, points=(50, 95, 99)):
    ordered = sorted(values)
    if not ordered:
        return {point: None for point in points}
    result = {}
    for point in points:
        index = min(len(ordered) - 1, int(round((point / 100.0) * (len(ordered) - 1))))
        result[point] = ordered[index]
    return result


def send_one(url, api_key, sender_id, recipient, body, batch, index, latencies, outcomes, lock):
    client_id = f"load-{uuid.uuid4().hex}"
    document = {"client_message_id": client_id, "sender_id": sender_id,
                "recipient": recipient, "body": body, "message_type": "standard"}
    path = "/v1/messages/batch" if batch else "/v1/messages"
    payload = {"messages": [document]} if batch else document
    headers = {"Content-Type": "application/json", "X-API-Key": api_key,
               "Idempotency-Key": f"load-idem-{client_id}"}
    request = urllib.request.Request(url + path, data=json.dumps(payload).encode(),
                                     headers=headers, method="POST")
    started = time.monotonic()
    try:
        with urllib.request.urlopen(request, timeout=30) as response:
            response.read()
            status = response.status
    except urllib.error.HTTPError as error:
        status = error.code
        error.read()
    except Exception:
        status = -1
    elapsed = time.monotonic() - started
    with lock:
        latencies.append(elapsed)
        outcomes[status] = outcomes.get(status, 0) + 1
    return index


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--url", required=True, help="gateway base URL, e.g. http://127.0.0.1:8080")
    parser.add_argument("--api-key", required=True)
    parser.add_argument("--sender-id", required=True)
    parser.add_argument("--recipient", default="989121234567")
    parser.add_argument("--rate", type=float, required=True, help="target messages/second")
    parser.add_argument("--duration", type=float, default=60.0, help="seconds to run")
    parser.add_argument("--batch", action="store_true", help="use /v1/messages/batch")
    parser.add_argument("--body-size", type=int, default=160, help="body characters")
    parser.add_argument("--concurrency", type=int, default=64, help="parallel HTTP workers")
    args = parser.parse_args()
    if args.rate <= 0 or args.duration <= 0 or args.concurrency < 1:
        parser.error("rate, duration and concurrency must be positive")
    if args.body_size < 1 or args.body_size > 900:
        parser.error("body-size must be between 1 and 900")

    body = "x" * args.body_size
    latencies = []
    outcomes = {}
    lock = threading.Lock()
    stop = threading.Event()

    with ThreadPoolExecutor(max_workers=args.concurrency) as pool:
        total = int(args.rate * args.duration)
        interval = 1.0 / args.rate
        start = time.monotonic()
        futures = []
        for index in range(total):
            if stop.is_set():
                break
            futures.append(pool.submit(send_one, args.url, args.api_key, args.sender_id,
                                       args.recipient, body, args.batch, index, latencies,
                                       outcomes, lock))
            target = start + (index + 1) * interval
            delay = target - time.monotonic()
            if delay > 0:
                time.sleep(delay)
            elif time.monotonic() - start > args.duration:
                break
        # Drain in-flight requests.
        for future in futures:
            future.result()
        stop.set()

    elapsed = time.monotonic() - start
    succeeded = outcomes.get(200, 0) + outcomes.get(202, 0)
    rejected = outcomes.get(503, 0) + outcomes.get(429, 0)
    summary = {
        "requested": len(futures),
        "duration_seconds": round(elapsed, 3),
        "achieved_rate_per_second": round(len(futures) / elapsed, 2) if elapsed else 0,
        "accepted": succeeded,
        "accepted_rate_per_second": round(succeeded / elapsed, 2) if elapsed else 0,
        "rejected": rejected,
        "errors": outcomes.get(-1, 0),
        "status_counts": {str(status): count for status, count in sorted(outcomes.items())},
        "latency_ms": {
            "p50": round(percentiles(latencies)[50] * 1000, 2) if latencies else None,
            "p95": round(percentiles(latencies)[95] * 1000, 2) if latencies else None,
            "p99": round(percentiles(latencies)[99] * 1000, 2) if latencies else None,
            "max": round(max(latencies) * 1000, 2) if latencies else None,
        },
    }
    print(json.dumps(summary, indent=2, sort_keys=True))
    if rejected or outcomes.get(-1, 0):
        sys.exit(1)


if __name__ == "__main__":
    main()
