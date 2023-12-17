# Production launch runbook — Phase 13

A controlled, canary-based release. **Do not enable high-volume customer
traffic until every launch gate below is checked.** Secrets are supplied as
files; never put credentials on a command line.

Reference configuration is `config/app.example.toml`; production hosts mount it
at `/etc/jazebeh/app.toml`. The admin CLI runs as:

```bash
jazebeh-gateway --role admin --command COMMAND --operator "$OPERATOR" \
    --reason "production launch" --input INPUT.json --config /etc/jazebeh/app.toml
```

## Before the canary

- [ ] Implement and validate the unified production Compose file. Follow the
      [maintenance-window deployment and restore procedure](../deploy/README.md).
      Verify role readiness and image version internally and probe TLS at
      `https://api.jazebeh.ir:8443`.
- [ ] Record the Phase 12 sustained ingress rate, backlog threshold and drain
      time. Restrict live sends to the funded test tenant and approved recipients
      until the canary passes.

## 1. Complete the Candoo sandbox contract tests

Run the sandbox runner against the real sandbox with a sandbox key:

```bash
python3 tests/contract/candoo_contract.py \
    build/Release/jazebeh-candoo-contract-test deploy/mock-candoo/server.py \
    --sandbox --base-url https://sandbox.candoosms.com \
    --api-key-file "$JAZEBEH_SECRETS_DIR/candoo_sandbox_key" \
    --sender 982100009999 --recipient 989121234567 \
    --messages-per-second CONTRACTUAL_MPS --requests-per-second CONTRACTUAL_RPS \
    --verify-batch-100
```

When archived identifiers are available, add `--archive-date YYYY-MM-DD
--archive-customer-id N --archive-message-id N` (all three together) to verify
the archived status lookups.

- [ ] Valid send, 100-item batch, rejected item, 401, insufficient credit, rate
      limit, timeout and response loss all behave as documented.
- [ ] `ACCEPTED` is never reported as `DELIVERED`.

## 2. Confirm and enter the contractual Candoo limits

- [ ] Obtain the contractual messages/second and (if specified)
      requests/second limits from Candoo.
- [ ] Enter them in the production configuration:

```toml
[candoo]
enabled = true            # only after the limits below are real
max_messages_per_second = CONTRACTUAL_MPS
max_requests_per_second = CONTRACTUAL_RPS   # 0 = unset, optional
```

- [ ] Leave `candoo.enabled = false` until this step is complete. Configuration
      validation rejects `enabled = true` with a zero limit.

## 3. Confirm status API limits, archive behavior and propagation

- [ ] Verify active status lookup by `customerId` and `messageId` in the
      sandbox, and the archived paths
      `/api/v3.0.1/get-status-archive-customer-id/YYYY-MM-DD` and
      `/api/v3.0.1/get-status-archive/YYYY-MM-DD`.
- [ ] Confirm the status API rate limits and the propagation delay, then set
      `candoo.status_poll_interval_seconds` and
      `candoo.verification_minutes` (15–120) accordingly.

## 4. Apply real pricing rules and verify sample calculations

```bash
cat > pricing.json <<'EOF'
{"tenant_id": "TEST-TENANT-UUID", "provider_id": "candoo", "encoding": "any",
 "amount_toman": 25, "rule_version": "launch-v1", "effective_from": "2026-01-01T00:00:00Z"}
EOF
jazebeh-gateway --role admin --command pricing-rule-create --operator "$OPERATOR" \
    --reason "production launch pricing" --input pricing.json --config /etc/jazebeh/app.toml
```

- [ ] Confirm per-segment pricing and breakdown with the business owner before
      any customer traffic.

## 5. Create the test tenant, sender and scoped API key

```bash
# tenant-create -> tenant_id
jazebeh-gateway --role admin --command tenant-create --operator "$OPERATOR" \
    --reason "launch test tenant" --input '{"name":"launch-canary"}' --config /etc/jazebeh/app.toml
# sender-upsert -> sender_id (provider_number from the Candoo contract)
jazebeh-gateway --role admin --command sender-upsert --operator "$OPERATOR" \
    --reason "launch test sender" --input '{"provider_number":"982100009999","label":"launch"}' --config /etc/jazebeh/app.toml
# sender-assign, provider-bind, then a scoped key:
jazebeh-gateway --role admin --command api-key-create --operator "$OPERATOR" \
    --reason "launch test key" --input '{"tenant_id":"TEST-TENANT-UUID","name":"launch-key",
      "scopes":["messages:send","messages:read","account:read","reports:read","inbound:read"],
      "requests_per_second":1000,"burst":1000}' --config /etc/jazebeh/app.toml
```

- [ ] The key has the minimum scopes required and nothing more.

## 6. Credit the test tenant manually

```bash
jazebeh-gateway --role admin --command wallet-top-up --operator "$OPERATOR" \
    --reason "launch test credit" --input '{"tenant_id":"TEST-TENANT-UUID",
      "amount_toman":10000,"external_reference":"launch-canary-topup","confirm":true}' \
    --config /etc/jazebeh/app.toml
```

## 7. Send a small number of test SMS

```bash
curl -sS -X POST https://api.jazebeh.ir:8443/v1/messages \
    -H "Content-Type: application/json" -H "X-API-Key: $TEST_KEY" \
    -H "Idempotency-Key: launch-canary-001" \
    -d '{"client_message_id":"launch-canary-001","sender_id":"SENDER-ID",
         "recipient":"989121234567","body":"launch canary","message_type":"standard"}'
```

## 8. Verify acceptance, delivery, verification window, settlement and refund

- [ ] `provider_accepted` is recorded; `ACCEPTED` is distinct from `DELIVERED`.
- [ ] Handset delivery appears through status polling within the verification
      window; `delivered` settles exactly once and the wallet is charged.
- [ ] A terminal failure reaches the refund path exactly once (72-hour age by
      default) and the wallet is credited.
- [ ] Ambiguous submissions reconcile through status lookup, never blind resend.

## 9. Verify customer reports and ledger

```bash
curl -sS -H "X-API-Key: $TEST_KEY" \
  'https://api.jazebeh.ir:8443/v1/reports/messages?from=...&to=...'
curl -sS -H "X-API-Key: $TEST_KEY" 'https://api.jazebeh.ir:8443/v1/reports/summary?...&granularity=total'
curl -sS -H "X-API-Key: $TEST_KEY" 'https://api.jazebeh.ir:8443/v1/account/ledger'
```

- [ ] Charge/refund amounts in reports match the ledger and the wallet balance.

## 10. Evaluate the canary and open customer traffic

- [ ] Confirm the small, manually initiated sends in steps 7–9 passed the
      delivery, settlement, refund and reporting checks.
- [ ] Open customer traffic in increments within the certified rate. Check
      queue age, provider outcomes, ledger reconciliation and disk headroom
      between increments. Pause intake on failed checks.

## 11. Monitor

| Signal | Source |
|---|---|
| Outbox age | `integration.worker_metrics` `oldest_unpublished_age_seconds` |
| Queue age | `integration.worker_metrics` `oldest_queued_age_seconds` |
| Provider limits | Redis `jazebeh:provider-window:*` (messages and requests) |
| Ambiguous submissions | `SELECT count(*) FROM messaging.messages WHERE status='submission_unknown'` |
| Wallet reconciliation | `integration.worker_metrics` `daily_reconciliation_healthy`, `daily_reconciliation_discrepancies` |
| API latency | Prometheus `jazebeh.http.duration` (p50/p95/p99) |
| Disk | Prometheus `NodeDiskSpaceLow`, `NodeDown` alerts |
| Backpressure | `/health/ready` (admission dependency) and HTTP 503 `admission_closed` |

## 12. Rollback and incident contacts

- [ ] Record the successful rollback rehearsal before opening customer traffic.
      If a release check fails or an incident requires rollback, pause ingress,
      drain workers and follow the [single-host rollback and
      recovery procedure](../deploy/README.md). Verify image/schema compatibility,
      reconcile ambiguous submissions and check readiness before reopening.
- [ ] Fill in the incident contact table and keep it current:

| Role | Name | Phone | Signal/Email |
|---|---|---|---|
| On-call engineer | | | |
| Candoo provider contact | | | |
| Business owner (pricing/refunds) | | | |
| Infrastructure/host provider | | | |

## Launch gates (all required)

- [ ] Sandbox contract tests pass (step 1).
- [ ] Contractual limits confirmed and entered; `candoo.enabled=true` (step 2).
- [ ] Status/archive limits and propagation confirmed (step 3).
- [ ] Pricing verified with the business owner (step 4).
- [ ] Canary messages accepted, delivered, settled, reported (steps 5–9).
- [ ] Monitoring green and rollback tested (steps 10–12).
