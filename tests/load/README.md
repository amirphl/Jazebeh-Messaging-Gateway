# Phase 12 load testing

`load_test.py` drives the acceptance endpoint at a target rate and reports
latency percentiles, achieved acceptance rate, and rejection/error counts. It is
a certification harness, not a benchmark suite: it must run against
production-shaped hardware and a Candoo sandbox, never against the live
provider or a production database without explicit authorization.

## Progressive test plan

Run against the deployed blue/green API with a scoped test key and a test
tenant credited with a large wallet balance:

```bash
python3 tests/load/load_test.py --url https://api.example.org --api-key "$KEY" \
    --sender-id "$SENDER" --rate 1000 --duration 120 --batch --body-size 160
```

1. Baseline a single acceptance transaction at 1k messages/s.
2. Increase to 5k, 10k, then 16.7k messages/s (the 1,000,000/minute target).
3. Repeat with many tenants and with one hot tenant sharing a single wallet
   (wallet-row contention is the expected bottleneck).
4. Vary batch size (1, 10, 100) and body size (GSM-7 and UCS-2 segments).
5. Run provider egress at the *configured Candoo* messages/s and requests/s,
   not at ingress peak.
6. Run status polling, reporting, archive and the refund job concurrently.
7. Run the peak rate for the expected several-minute window, then soak.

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
- 1M/min is enabled only when the deployed hardware passes with headroom;
  otherwise publish the lower tested admission limit.
