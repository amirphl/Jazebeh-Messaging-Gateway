# Phase 12 load testing

`load_test.py` drives the acceptance endpoint at a target rate and reports
latency percentiles, achieved acceptance rate, and rejection/error counts. It is
a certification harness, not a benchmark suite: it must run against
production-shaped hardware and a Candoo sandbox, never against the live
provider or a production database without explicit authorization.

## Progressive test plan

Use an isolated single-host deployment matching the [Phase 11 resource
budget](../../deploy/README.md), sandbox credentials, approved test recipients
and a funded test tenant. Run the generator from another machine. The URL below
represents the isolated test host with TLS on the production port.

```bash
python3 tests/load/load_test.py --url https://gateway-test.example.org:8443 --api-key "$KEY" \
    --sender-id "$SENDER" --recipient "$TEST_RECIPIENT" --rate 1 --duration 120
```

1. Start at one message/s to verify acceptance, provider routing and measurement.
   Increase in steps while latency, backlog, memory, disk and egress stay within
   the agreed limits. Record achieved throughput at each step.
2. Repeat with many tenants and with a hot tenant sharing a wallet. Exercise
   realistic batch sizes and GSM-7/UCS-2 bodies. The supplied generator uses
   one tenant, ASCII text and one message per request even with `--batch`.
   Use representative test fixtures for the additional cases.
3. Run status polling, reporting, archive and refunds concurrently. Keep provider
   egress within both contractual limits. Measure peak backlog and the time it
   takes to drain after each burst.
4. Soak at the proposed rate. Record CPU contention, memory pressure, SSD/WAL
   growth and free space alongside latency and lag. Stop increasing load when
   headroom erodes. Document the highest passing rate with headroom, soak
   duration, working backlog threshold and drain time for the launch operator.

## Measurements

The harness reports client-side p50/p95/p99 and acceptance rates. Correlate
with the OpenTelemetry metrics exported to Prometheus (`jazebeh.http.duration`,
`jazebeh.http.requests`, `jazebeh.http.errors`, `jazebeh.database.duration`) and
the database-side `integration.worker_metrics` (unpublished/queued outbox age),
Kafka consumer lag, Redis latency, provider TPS, and PostgreSQL disk/WAL growth.

## Acceptance criteria

- No committed accepted message disappears after API/worker crashes.
- No duplicate charge/refund after replay; ambiguous requests are not resent.
- Backpressure (`admission.*`) rejects before the database/disk is exhausted.
- Provider limits are never exceeded.
- Demonstrate service restart and replay, interrupted deployment and isolated
  restore. Record the recoverable point and recovery time.
- Use the measured rate for launch. Phase 17 owns the 1M/min scale target.
