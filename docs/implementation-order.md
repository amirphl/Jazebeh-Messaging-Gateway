# Jazebeh Messaging Gateway --- Implementation Order

**Document:** `docs/implementation-order.md`\
**Specification baseline:** Jazebeh Messaging Gateway v1.0\
**Status:** Approved implementation sequence\
**Target stack:** C++23 · Linux containers · Ubuntu 24.04 server hosts ·
Docker Compose · PostgreSQL · Kafka · Redis\
**Public API:** `https://api.jazebeh.ir:8443/v1`\
**Environments:** Local development and production only; no staging
environment in v1.

------------------------------------------------------------------------

## 1. Purpose

This document defines the order in which the Jazebeh Messaging Gateway
must be implemented. It is intended to be used as the working plan by
the developer or coding agent.

The implementation must proceed in dependency order. Each phase must
produce a working, tested increment before the next phase begins. Do not
implement all provider features first and postpone persistence,
idempotency, finance, recovery or security.

The v1 system is a modular monolith with separately runnable API and
worker roles. It is not a microservice fleet. PostgreSQL is the source
of truth; Kafka transports durable work notifications/events; Redis is
used for distributed rate limiting and short-lived caching only.

## 2. Confirmed v1 scope

### Included in v1

-   Multi-tenant customer accounts and multiple API keys per customer.
-   API-key scopes/permissions, sender-number assignments and
    customer-specific preferred provider.
-   Customer SMS single-send and batch-send APIs.
-   Required idempotency keys.
-   Durable message acceptance and provider submission.
-   Candoo SMS single/batch submission, with batches of at most 100
    messages per Candoo request.
-   Configurable Candoo message-per-second and optional
    request-per-second limits.
-   Safe retry, exponential backoff, jitter, circuit breaking and
    ambiguous-submission reconciliation.
-   Active and archived Candoo delivery-status lookup.
-   Configurable delivery-status verification window, initially 15--120
    minutes.
-   Inbound SMS retrieval through Candoo's inbound-message API
    (polling), not inbound webhooks.
-   Candoo account-balance lookup for administrator operations.
-   Customer status, balance, ledger and reporting APIs.
-   Daily, weekly, monthly and custom-range reports.
-   Toman wallet, configurable pricing function, manual top-ups,
    reservations, settlements and nightly refunds.
-   One Ubuntu 24.04 host with one production Compose configuration for ingress,
    gateway roles, PostgreSQL, Kafka, Redis, backup tooling and lean monitoring.
-   Local Docker-based development, CI/CD and maintenance-window releases.
-   Off-host backups, WAL archiving and tested manual recovery.

### Explicitly deferred, but extension points must exist

-   Candoo inbound SMS webhooks.
-   Candoo messenger profile retrieval and file upload/list/retrieval.
-   Mixed SMS + messenger send requests.
-   Bale and Rubika adapters.
-   Customer outbound delivery webhooks.
-   Customer WebSocket status streaming.
-   Automatic provider failover and advanced routing.
-   Customer-facing frontend/dashboard.
-   Customer-specific suppression/opt-out enforcement until its business
    and policy rules are decided.
-   HA clusters for PostgreSQL, Kafka and Redis.

Do not implement deferred functionality in v1 merely because an
interface exists. Keep the extension point small and explicit.

## 3. Non-negotiable engineering invariants

These rules apply in every phase:

1.  **PostgreSQL is authoritative** for accepted messages, tenant
    configuration, idempotency, wallet balances/ledger, provider
    attempts, inbound records and archive metadata.
2.  **No acknowledged message is lost due to an API or worker process
    crash.** Return `202 Accepted` only after the acceptance transaction
    commits.
3.  **Internal processing is at-least-once.** Use transactional outbox,
    consumer inbox/deduplication and idempotent state transitions.
4.  **Do not claim exactly-once handset delivery.** The Candoo
    specification does not guarantee provider-side idempotency for
    repeated `customerId` values.
5.  **Never blindly retry an ambiguous provider submission.** Reconcile
    it using the provider correlation ID/status API before deciding
    whether another submission is safe.
6.  **No distributed PostgreSQL/Kafka 2PC.** Use the outbox/inbox
    pattern.
7.  **No financial floating point.** Store Toman as integer `BIGINT`;
    use checked arithmetic or `__int128` for intermediate calculations.
8.  **The immutable double-entry ledger is authoritative.** A balance
    projection may be maintained for fast reads but cannot be changed
    without a balanced journal and audit record.
9.  **No provider call or Kafka wait inside a PostgreSQL business
    transaction.** Keep database transactions short.
10. **Redis is not a durable queue or financial database.** If Redis
    cannot enforce a required rate limit, fail closed with `503`.
11. **Provider limits are global across all app instances.** The Candoo
    messages/s and requests/s limits must not be enforced independently
    per worker.
12. **No automatic provider failover in v1.** Resolve one configured
    preferred provider for the tenant/channel.
13. **No secrets in source control, logs, traces, metrics, command-line
    arguments or example configuration.**
14. **Preserve image rollback compatibility.** Use expand/contract migrations
    and verify the prior image against the resulting schema.
15. **No archive pruning until the archive copy has been verified and is
    queryable.**
16. **No production claim of 1,000,000 messages/minute until the
    complete system has passed capacity tests on the actual provisioned
    hardware.**

## 4. Overall implementation sequence

  ---------------------------------------------------------------------------
                  Order Phase            Main result      Must be completed
                                                          before
  --------------------- ---------------- ---------------- -------------------
                      0 Repository and   Reproducible     All implementation
                        engineering      C++23 build and  
                        baseline         CI skeleton      

                      1 Local runtime    Local            Database/business
                        foundation       dependencies,    work
                                         app skeleton,    
                                         config, context, 
                                         health and       
                                         telemetry        

                      2 Database         Migration        Identity and
                        foundation       framework,       finance
                                         schemas,         
                                         connection pools 
                                         and transaction  
                                         conventions      

                      3 Tenant identity  Tenants, API     Public customer API
                        and admin CLI    keys, scopes,    
                                         senders and      
                                         provider         
                                         bindings         

                      4 Financial core   Pricing          Message acceptance
                                         interface,       
                                         wallet, ledger,  
                                         top-up and       
                                         reservation      
                                         primitives       

                      5 Public API       OpenAPI, Swagger Customer send
                        contract and     UI, auth, scopes endpoint
                        security         and distributed  
                                         rate limiting    

                      6 Durable message  Idempotency,     Kafka submission
                        acceptance       validation,      
                                         batch            
                                         reservation,     
                                         message rows and 
                                         outbox           

                      7 Kafka and worker Outbox relay,    Provider submission
                        runtime          inbox, leases,   
                                         retries and      
                                         recovery loops   

                      8 Candoo SMS       Candoo adapter,  Real provider
                        submission       batching, global sending
                                         TPS controls and 
                                         reconciliation   

                      9 Status, inbound  Status           Financially correct
                        and finance      verification,    v1
                        lifecycle        settlements,     
                                         refunds and      
                                         inbound SMS      
                                         polling          

                     10 Reporting and    Customer         Production data
                        archive          reports,         retention
                                         rollups, archive 
                                         router and safe  
                                         pruning          

                     11 Single-host      Compose, TLS,    Capacity testing
                        operations       restore drill

                     12 Capacity and     Measured limits  Production canary
                        recovery         and recovery

                     13 Production       Sandbox, pricing General availability
                        launch           and canary gates

                     14 Post-v1 features Product extensions after launch
                     15 Multi-server     Placement and replication
                     16 Availability     Failover and host-loss drills
                     17 Scalability      Horizontal scaling and certification

  ---------------------------------------------------------------------------

Observability must be introduced in Phase 1 and expanded in Phase 11; it
must not be postponed until the end.

------------------------------------------------------------------------

## 5. Phase 0 --- Repository and engineering baseline

### Implement

1.  Create the Git repository.
2.  Establish the initial directory layout:
    -   `src/domain`
    -   `src/application`
    -   `src/ports`
    -   `src/adapters`
    -   `src/entrypoints`
    -   `tests/unit`
    -   `tests/integration`
    -   `tests/contract`
    -   `tests/fault_injection`
    -   `tests/load`
    -   `migrations`
    -   `openapi`
    -   `config`
    -   `deploy`
    -   `scripts`
    -   `docs`
3.  Add CMake, Ninja, Conan 2 and a committed dependency lockfile.
4.  Pin compiler, dependency and base-container versions. Do not use
    floating `latest` tags for production images.
5.  Add formatting and static-analysis configuration: clang-format,
    clang-tidy and compiler warnings.
6.  Add GoogleTest and a minimal test executable.
7.  Add GitHub Actions for configure, build, test, formatting, static
    analysis and dependency/security checks.
8.  Add a minimal `jazebeh-gateway --version` command and a documented
    build command.

### Acceptance criteria

-   A clean pinned Linux environment (Alpine 3.20 in CI) can build the
    project from a fresh clone; Ubuntu is not a container requirement.
-   Dependencies resolve from the committed lockfile.
-   Unit tests run in CI.
-   The build has no unexplained compiler warnings.
-   No production credentials are required to build or test.

### Do not do yet

-   Do not implement Candoo HTTP calls.
-   Do not create microservice repositories.
-   Do not add a complex plugin framework.
-   Do not tune for 16,667 messages/second before the basic end-to-end
    path exists.

------------------------------------------------------------------------

## 6. Phase 1 --- Local runtime foundation

### Implement

1.  Create the local Docker Compose environment:
    -   PostgreSQL;
    -   Kafka in KRaft mode;
    -   Redis;
    -   deterministic mock Candoo HTTP server.
2.  Create the application executable with explicit roles/configuration:
    -   `api`;
    -   `outbox-relay`;
    -   `submit-worker`;
    -   `status-worker`;
    -   `inbound-sync-worker`;
    -   `refund-worker`;
    -   `admin`.
3.  Add typed TOML configuration plus environment-variable overrides.
4.  Validate configuration at startup. Missing required secrets, invalid
    limits, invalid URLs, invalid pool sizes or unsafe production
    settings must stop startup with a clear error.
5.  Add secret redaction and safe configuration diagnostics.
6.  Implement `OperationContext` and `JobContext`, inspired by Go:
    -   request/job ID;
    -   correlation ID and trace context;
    -   tenant identity where applicable;
    -   deadline and timeout;
    -   cancellation/stop token;
    -   safe metadata.
7.  Propagate context explicitly through controller → application
    service → provider/database operation and through job/event
    handlers. Do not use a global context or thread-local request state.
8.  Add structured logging with request ID, trace ID, process role,
    version and host.
9.  Add OpenTelemetry tracing and metrics instrumentation.
10. Add liveness, readiness and dependency health endpoints.
11. Implement graceful shutdown: stop accepting new work, drain bounded
    in-flight work, release leases and close pools.

### Acceptance criteria

-   One documented command starts the local dependencies and
    application.
-   Every process role starts independently.
-   Configuration precedence and validation are tested.
-   Cancellation and deadlines propagate through asynchronous
    operations.
-   A sample HTTP request can be traced and logged end-to-end.
-   Logs never contain API keys, message bodies or full recipient
    numbers.
-   Readiness fails when a required dependency is unavailable; liveness
    does not simply mirror readiness.

------------------------------------------------------------------------

## 7. Phase 2 --- Database foundation

### Implement

1.  Add ordered, versioned SQL migrations and a migration lock.
2.  Create schemas with clear ownership, for example:
    -   `identity`;
    -   `messaging`;
    -   `provider`;
    -   `finance`;
    -   `integration`;
    -   `reporting`;
    -   `archive`;
    -   `audit`.
3.  Add common identifiers, timestamps, status enums/check constraints
    and foreign-key conventions.
4.  Add repositories using parameterized SQL and prepared statements
    where supported.
5.  Use Drogon's bounded PostgreSQL connection pool. Set a single total
    connection budget across API and worker roles.
6.  Add transaction helpers with explicit commit/rollback and
    exception/error handling.
7.  Use `READ COMMITTED` by default, unique constraints and explicit row
    locks for business invariants.
8.  Add short statement/lock timeouts and query timing metrics.
9.  Add a migration compatibility test against the previous schema
    version.
10. Define partitioning strategy for high-volume message and
    provider-status tables before those tables accumulate production
    data.

### Acceptance criteria

-   Migrations can create a fresh database and upgrade a previous
    schema.
-   A failed migration leaves the database in a known state.
-   Transaction rollback is tested.
-   Connection-pool exhaustion is bounded and observable.
-   No repository opens its own unbounded pool.
-   The schema supports tenant isolation and the planned
    message/finance/outbox workflows.

------------------------------------------------------------------------

## 8. Phase 3 --- Tenant identity, authorization and admin CLI

### Implement

1.  Tenant/customer create, read, update, disable operations.
2.  Multiple API keys per tenant.
3.  Generate high-entropy API keys once; store only a strong keyed hash
    or secure hash representation, never the plaintext key.
4.  Support key revocation, rotation, expiry and last-used metadata.
5.  Add scopes/permissions such as:
    -   `messages:send`;
    -   `messages:read`;
    -   `senders:read`;
    -   `account:read`;
    -   `reports:read`;
    -   `inbound:read`.
6.  Assign sender IDs/numbers to tenants. Customers must not supply
    arbitrary Candoo `srcNum`.
7.  Add one preferred provider binding per tenant/channel. No fallback
    routing.
8.  Build the secure admin CLI:
    -   tenant create/update/disable;
    -   API key create/list/revoke;
    -   sender assignment/revocation;
    -   provider binding;
    -   rate-limit configuration;
    -   audit-log query.
9.  Add an immutable audit record for every administrative mutation.
10. Add tenant-isolation tests for every repository/query path.

### Acceptance criteria

-   A tenant can have multiple keys, all sharing the same wallet later.
-   Revoked keys stop working immediately or within a documented bounded
    cache-invalidation interval.
-   A key cannot use scopes it was not granted.
-   A tenant cannot access another tenant's senders, messages, balance
    or reports.
-   Sender selection is validated against server-side assignments.
-   Every admin mutation identifies the operator and reason.

------------------------------------------------------------------------

## 9. Phase 4 --- Financial core

Implement this before accepting billable messages.

### Implement

1.  Create one shared Toman wallet per tenant. No subaccounts in v1.
2.  Store money as integer `BIGINT` Toman. Never use floating point.
3.  Use checked integer arithmetic or `__int128` for intermediate
    multiplication and aggregation.
4.  Implement immutable double-entry ledger journals and entries.
5.  Implement a wallet balance projection for fast reads, updated in the
    same transaction as ledger entries.
6.  Implement a replaceable `IPricingPolicy`/pricing function:
    -   input includes tenant, provider, channel, message type, sender,
        segment count, encoding and effective time;
    -   output includes integer Toman amount, rule version and
        breakdown.
7.  Implement a deterministic test pricing policy. Do not invent the
    real business formula.
8.  Snapshot the quote, rule version and breakdown with each accepted
    message. A later tariff change must not rewrite old message prices.
9.  Implement manual admin top-up with confirmation, operator, reason
    and external reference.
10. Implement reservation, settlement, release and refund operations
    with unique idempotency references.
11. Add a financial reconciliation command/job.

### Acceptance criteria

-   Every journal balances: total debits equal total credits.
-   No direct balance update path exists.
-   Repeating a top-up/reservation/settlement/refund operation cannot
    duplicate its effect.
-   Wallet projection equals the ledger-derived balance.
-   Arithmetic overflow is rejected before database write.
-   No send can be accepted without a valid price quote and successful
    reservation.

------------------------------------------------------------------------

## 10. Phase 5 --- Customer API contract, authentication and rate limiting

### Implement contract-first

1.  Finalize `openapi/openapi-v1.yaml` as the canonical public API
    contract.
2.  Implement the customer API base path `/v1`.
3.  Add Swagger UI generated from the same OpenAPI file and serve the
    raw YAML.
4.  Add API-key authentication and scope authorization middleware.
5.  Add stable request IDs and RFC 9457-style error responses.
6.  Add `Idempotency-Key` requirements to message-creation operations.
7.  Implement distributed Redis rate limiting:
    -   per API key;
    -   per client IP;
    -   provider-wide Candoo messages/second;
    -   optional provider requests/second.
8.  Use atomic Redis Lua scripts/functions for token consumption.
9.  Trust forwarded client IP headers only from configured HAProxy
    addresses.
10. Fail closed with `503` if Redis cannot safely enforce a required
    limit.
11. Add `429` responses with `Retry-After` and documented rate-limit
    headers.
12. Add request-body size limits, batch size limits and input
    validation.

### OpenAPI workflow

Every API change must update the OpenAPI contract in the same pull
request. CI must lint and validate the spec, run contract tests, check
breaking changes against the last released contract, and publish Swagger
UI from that exact spec. Do not depend on reverse-engineering arbitrary
C++ source into a complete contract.

### Acceptance criteria

-   Swagger UI and the raw OpenAPI document are accessible.
-   The public contract matches implemented routes and examples.
-   Invalid keys, missing scopes and cross-tenant access are rejected.
-   Per-key and per-IP limits work across multiple application
    processes.
-   Redis outage causes the documented fail-closed behavior.
-   Breaking API changes are detected in CI.

------------------------------------------------------------------------

## 11. Phase 6 --- Durable message acceptance

This phase creates the most important business transaction.

### Implement

1.  Define provider-neutral SMS message DTOs and domain states.
2.  Validate recipient, assigned sender, body, message type, delivery
    options and tenant permissions.
3.  Normalize Iranian phone numbers to Candoo's required `98...` format.
4.  Enforce Candoo v1 body constraints and separate character/byte-size
    validation.
5.  Implement single-message and batch endpoints.
6.  Require one `Idempotency-Key` per send request and a stable
    `client_message_id` per message item.
7.  Canonicalize request payloads and store a request hash.
8.  Same idempotency key + same payload returns the original accepted
    response.
9.  Same idempotency key + different payload returns `409 Conflict`.
10. Implement batch all-or-nothing validation and reservation.
11. In one PostgreSQL transaction, persist:
    -   idempotency request/result;
    -   message rows;
    -   pricing snapshots;
    -   aggregate wallet reservation and per-message allocations;
    -   acceptance audit record;
    -   transactional outbox events.
12. Return `202 Accepted` only after commit.

### Acceptance criteria

-   Killing the API after commit does not lose accepted messages.
-   Killing the API before commit leaves no partial message, reservation
    or outbox rows.
-   Retrying an identical request returns the original response.
-   Reusing an idempotency key with a different payload returns `409`.
-   An invalid or underfunded batch creates no partial messages or
    reservations.
-   No provider HTTP call occurs in the acceptance transaction.

------------------------------------------------------------------------

## 12. Phase 7 --- Kafka, outbox/inbox and worker runtime

### Implement

1.  Create Kafka topics explicitly; disable automatic topic creation.
2.  Start with a modest partition count (for example 12) and benchmark
    before changing it.
3.  Key message events by `message_id` to preserve per-message ordering.
4.  Implement the outbox relay:
    -   claim rows using short leases and `FOR UPDATE SKIP LOCKED`;
    -   publish with librdkafka idempotent producer and `acks=all`;
    -   wait for delivery callback;
    -   mark published in PostgreSQL.
5.  Implement consumer inbox/deduplication:
    -   insert `(consumer_name, event_id)` with unique constraint;
    -   apply business state transition and any next outbox event in one
        DB transaction;
    -   commit DB first;
    -   commit Kafka offset only after DB commit.
6.  Implement bounded worker concurrency, leases and stale-lease
    recovery.
7.  Implement dead-letter handling and operator-visible failure reasons.
8.  Implement reconciliation loops for unpublished outbox rows, queued
    messages without leases, expired leases and stuck jobs.
9.  Add process-role activation/leases so blue and green deployments do
    not execute singleton scheduled jobs twice.
10. Ensure Kafka event payloads contain IDs and small metadata, not
    message bodies, phone numbers or credentials.

### Acceptance criteria

-   Duplicate Kafka delivery causes no duplicate business or financial
    effect.
-   A crash after DB commit but before offset commit safely replays.
-   A crash after Kafka acknowledgement but before outbox marking can
    publish a duplicate, and consumers handle it.
-   Expired worker leases are recovered.
-   Kafka outage does not lose committed outbox records.
-   Queue depth/backlog and oldest-event age are observable.

------------------------------------------------------------------------

## 13. Phase 8 --- Candoo SMS submission adapter

Implement only after durable acceptance and worker recovery are proven.

### Implement

1.  Define small capability-based provider ports:
    -   SMS submission;
    -   delivery-status lookup;
    -   inbound SMS retrieval.
2.  Implement the Candoo adapter behind those ports.
3.  Keep provider credentials in secrets/configuration, never in tenant
    tables or logs.
4.  Implement `/api/v3.0.1/send`.
5.  Map Jazebeh message types to Candoo `type`.
6.  Map provider `retryCount` and `validityPeriod` separately from
    gateway HTTP retries.
7.  Generate a unique Candoo `customerId` correlation value for each
    message.
8.  Send provider batches of no more than 100 items.
9.  Map response items using `customerId`, never by response-array
    position.
10. Distinguish:
    -   HTTP request success;
    -   provider `ACCEPTED`;
    -   provider `REJECTED`;
    -   ambiguous response;
    -   handset delivery status.
11. Implement the global Candoo messages/second limit and optional
    requests/second limit.
12. Implement bounded in-flight HTTP requests, connection reuse and
    batch flushing.
13. Implement exponential backoff with jitter for safe retryable
    failures.
14. Add circuit breaker and provider health state.
15. For timeout/lost response after possible transmission, mark
    submission ambiguous and reconcile; do not blindly resend.
16. Build deterministic mock-provider and sandbox contract tests.

### Acceptance criteria

-   The configured Candoo messages/s and requests/s limits cannot be
    exceeded by multiple workers/app nodes.
-   Batch responses are correctly correlated even when order differs.
-   Partial/missing/unparseable responses are not silently treated as
    success.
-   `ACCEPTED` is not shown as `DELIVERED`.
-   Provider timeout after transmission does not trigger an unsafe blind
    retry.
-   Sandbox tests cover valid send, 100-item batch, rejected item, 401,
    400/insufficient credit, rate limit, timeout and response loss.

### Production gate

Do not enable real sending until the actual Candoo contractual
messages/s and requests/s limits are entered and verified. Do not guess
these values.

------------------------------------------------------------------------

## 14. Phase 9 --- Delivery status, inbound SMS and finance lifecycle

### Delivery status

1.  Implement active status lookup by Candoo `customerId`.
2.  Implement status lookup by Candoo `messageId`.
3.  Implement archived status lookup with the exact date/path behavior
    verified against the Candoo sandbox.
4.  Persist every status observation with timestamp and raw provider
    status/code.
5.  Map provider statuses to Jazebeh's normalized status model.
6.  Implement configurable status polling and verification:
    -   verification window configurable from 15 to 120 minutes;
    -   initial proposed default 60 minutes;
    -   status polling interval configurable independently;
    -   unresolved/unknown messages remain reserved and are reconciled
        later.
7.  Emit durable internal `message.status.changed` events. Customer
    webhooks and WebSockets are not implemented yet, but future
    consumers must be able to subscribe without changing message-state
    logic.

### Settlement and refunds

1.  Settle verified `DELIVERED` messages exactly once.
2.  Keep uncertain, `PENDING`, `ENQUEUED`, `NOT FOUND` and ambiguous
    messages reserved.
3.  Implement the nightly refund job:
    -   default eligibility age 72 hours;
    -   configurable age and schedule;
    -   process only verified terminal refundable states: `FAILED`,
        `BLACKLISTED`, `REJECTED`;
    -   use bounded claims with `FOR UPDATE SKIP LOCKED`;
    -   group operations by tenant to reduce wallet-row contention;
    -   unique refund reference per message;
    -   update ledger, wallet projection and message financial state in
        one transaction.
4.  Implement immediate reservation release only for definitive
    pre-acceptance rejection.
5.  Implement late-status-correction handling: append the new
    observation, mark finance for review and never rewrite old ledger
    journals.
6.  Add daily wallet/ledger/message reconciliation.

### Inbound SMS

1.  Implement Candoo inbound-message API polling.
2.  Persist inbound records and provider IDs.
3.  Implement tenant/service-number isolation and inbound customer API.
4.  Implement paging and supported filters.
5.  Do not implement Candoo inbound webhook in v1.

### Acceptance criteria

-   Replaying a status observation cannot duplicate settlement/refund.
-   No refund is made for `NOT FOUND`, `PENDING`, `ENQUEUED` or
    unresolved submission.
-   Every delivered message has at most one settlement.
-   Every refundable message has at most one refund/release.
-   A late provider correction never silently rewrites financial
    history.
-   Inbound messages cannot leak across tenants.

------------------------------------------------------------------------

## 15. Phase 10 --- Reporting and archive

### Reporting

1.  Implement cursor/keyset pagination for message reports.
2.  Support filtering by date range, provider, message type, sender,
    normalized status and client reference/campaign ID.
3.  Implement daily, weekly, monthly and custom-range summaries.
4.  Add indexes and daily/monthly rollups based on measured query plans.
5.  Include wallet charge/refund information from ledger-linked
    financial operations.
6.  Keep message bodies out of reports by default; allow authorized
    `include_body` explicitly.
7.  Keep API response shape the same whether data is hot or archived.

### Archive

1.  Define an `IMessageArchive` abstraction and archive catalog.
2.  Choose the initial archive target (separate archive database and/or
    object storage) before pruning production partitions.
3.  Export old partitions in bounded jobs.
4.  Include message details, provider attempts, status observations,
    inbound records and required report dimensions.
5.  Calculate checksums and row counts.
6.  Load/verify the archive copy and run representative report queries
    against it.
7.  Mark a partition archived only after verification.
8.  Route historical queries through the archive catalog while
    preserving the same customer API.
9.  Detach/drop old hot partitions only after archive verification and
    retention approval.
10. Make archive jobs resumable and idempotent.

### Acceptance criteria

-   Current-month data is available immediately from the hot database.
-   Older data remains queryable through the same customer-facing API.
-   An interrupted archive operation cannot delete the only copy.
-   Row counts, checksums and sample queries are verified before
    pruning.
-   Financial ledger and audit records are retained and are not casually
    pruned with message detail.
-   Archive read failures are visible and do not return misleading empty
    reports.

------------------------------------------------------------------------

## 16. Phase 11 --- Single-server production operations

Target one Ubuntu 24.04 server with 12 GB available RAM, 36 CPU cores and
100 GB available SSD. Define one production Compose file for HAProxy, one
instance per gateway role, PostgreSQL, a single KRaft broker, Redis,
pgBackRest and lean monitoring. The implementation is in
[`deploy/compose/production.yml`](../deploy/compose/production.yml);
host resource, TLS, capacity and live launch verification remain external gates.
A host outage stops the entire gateway until manual recovery.

Before certification, verify that only the configurable HTTPS port (default
8443) is published, monitoring stays within its budget, and the gateway
survives a maintenance-window release and image rollback. Test off-host backup
and WAL replay into an isolated database. Record the recoverable point and
elapsed recovery time. The [deployment guide](../deploy/README.md) specifies
the resource budget, certificate renewal and release procedure.

## 17. Phase 12 --- Single-server capacity and recovery certification

Start at low ingress and increase it in measured steps. Exercise realistic
batch sizes, many tenants and a hot wallet alongside status polling,
reporting, refunds and archiving. Keep Candoo egress within both contractual
limits. Measure API latency, accepted messages/s, DB and pool latency,
Redis latency, outbox age, Kafka lag, backlog drain time, memory pressure
and SSD/WAL growth. Soak at the proposed rate with operating headroom.
Record the sustainable admission limit and matching backlog thresholds
using the [load-test procedure](../tests/load/README.md).

### Fault injection

Test at minimum:

-   API process crash before and after acceptance commit;
-   worker crash before and after provider request transmission;
-   Candoo accepts but HTTP response is lost;
-   Kafka unavailable and Kafka process restart;
-   PostgreSQL restart and connection loss;
-   Redis unavailable;
-   disk near full;
-   duplicate/reordered Kafka events;
-   expired worker leases;
-   interrupted release and manual recovery during worker activity;
-   archive interrupted and checksum mismatch;
-   backup restore to an isolated instance.

### Acceptance criteria

-   No committed accepted message disappears after API/worker process
    crashes.
-   No duplicate customer charge/refund occurs after replay.
-   Ambiguous provider requests are not blindly resent.
-   Backpressure rejects safely before the database/disk is exhausted.
-   Provider limits are never exceeded.
-   Backup restore and operational recovery meet the agreed RPO/RTO.
-   Publish the highest passing rate with headroom, the backlog threshold and
    the observed recovery time. The one-million-messages/minute target moves
    to Phase 17.

------------------------------------------------------------------------

## 18. Phase 13 --- Production launch

Follow the [launch runbook](production-launch.md) on the single instance at
`https://api.jazebeh.ir:8443`. Record the Phase 12 limits before opening ingress.

1.  Complete Candoo sandbox contract tests.
2.  Confirm contractual Candoo message/s and request/s limits and enter
    them in production configuration.
3.  Confirm Candoo status API limits, archived lookup behavior and
    status propagation characteristics.
4.  Apply real pricing rules and verify sample calculations with the
    business owner.
5.  Create a test tenant, sender assignment and scoped API key.
6.  Credit the test tenant manually.
7.  Send a small number of test SMS messages.
8.  Verify provider acceptance, handset delivery status, status
    verification window, settlement and refund paths.
9.  Verify customer reports and ledger.
10. Run a small production canary before increasing the configured
    ingress limit.
11. Monitor outbox age, queue age, provider limits, ambiguous
    submissions, wallet reconciliation and disk.
12. Document rollback and incident contacts.

Do not enable high-volume customer traffic until all launch gates pass.

------------------------------------------------------------------------

## 19. Phase 14 --- Post-v1 extensions

Implement these as separate, independently reviewed changes after the
core SMS gateway is stable:

1.  Add a second SMS provider using the provider adapter contract suite.
2.  Add further SMS providers (target five or six additional providers).
3.  Add routing policies while preserving customer-specific preferred
    provider as the default.
4.  Add controlled provider failover only after ambiguous submission
    handling is proven for each provider.
5.  Add customer delivery webhooks by consuming the existing durable
    `message.status.changed` events; sign with HMAC, retry and
    dead-letter.
6.  Add authenticated tenant-scoped WebSocket subscriptions over the
    same event stream. REST status remains the source of truth.
7.  Add Candoo inbound webhooks.
8.  Add messenger profile and media capabilities.
9.  Add Bale/Rubika or other messenger adapters.
10. Add mixed SMS/messenger requests only after channel-neutral request
    semantics and capability validation are designed.
11. Add customer suppression/opt-out enforcement after business, legal
    and provider rules are decided.

Phases 15–17 own the deferred infrastructure work.

## 20. Phase 15 --- Multi-server deployment and replication

Separate application, data and monitoring workloads across hosts. Secure
inter-host traffic, provision replicas for PostgreSQL, Kafka and Redis, and
document replica recovery. Rehearse migration and rollback and record lag
and recovered data at a known write position before accepting this phase.

## 21. Phase 16 --- Fault tolerance and high availability

Place redundant ingress, application instances and data services in independent
failure domains. Implement failover and fencing for writers and singleton jobs.
Remove a host under traffic and measure interruption and data loss against agreed
recovery objectives. Reconcile accepted messages, provider attempts and the ledger.

## 22. Phase 17 --- Scalability

Scale API and worker instances horizontally. Use measured bottlenecks to tune
partitions, database capacity and admission control. Publish peak and soak rates,
latency, drain time and headroom. Certify the one-million-messages/minute ingress
target only after the full workload sustains it and drains within the agreed window.

------------------------------------------------------------------------

## 23. First 10 pull requests

Use this as the immediate coding sequence. Each PR should be small
enough to review and should leave `main` buildable.

  -------------------------------------------------------------------------------------------------------
                            PR Scope                                          Required proof
  ---------------------------- ---------------------------------------------- ---------------------------
                             1 CMake, Conan lock, C++23 executable, CI,       Fresh clone builds and CI
                               formatting and unit-test skeleton              passes

                             2 Local Compose: PostgreSQL, Kafka, Redis and    One command starts healthy
                               deterministic mock provider                    dependencies

                             3 Typed configuration, secret redaction,         Config/context/health
                               `OperationContext`, logging, tracing and       integration tests
                               health endpoints                               

                             4 Migration framework, initial schemas,          Fresh DB migration and
                               PostgreSQL pool and transaction helpers        rollback tests

                             5 Tenant/API-key/scope/sender/provider-binding   Tenant isolation and key
                               domain and admin CLI                           revocation tests

                             6 Toman ledger, wallet projection, manual top-up Balanced journals, overflow
                               and pricing interface                          and idempotency tests

                             7 OpenAPI contract, Swagger UI, auth middleware  Contract CI and
                               and Redis key/IP rate limiter                  multi-process limiter tests

                             8 Idempotent single/batch acceptance, aggregate  Crash-before/after-commit
                               reservation and transactional outbox           and duplicate-request tests

                             9 Kafka outbox relay, inbox consumers, leases    Duplicate event and
                               and reconciliation                             crash-window tests

                            10 Candoo SMS adapter, provider batching, global  Sandbox contract suite
                               rate limit and safe ambiguous outcome handling passes
  -------------------------------------------------------------------------------------------------------

After PR 10, continue with status reconciliation, inbound SMS,
settlement/refunds, reporting/archive and production deployment.

Do not combine all ten PRs into one large change.

------------------------------------------------------------------------

## 24. Definition of done for every phase and pull request

A phase is complete only when:

-   The code compiles with the pinned toolchain and dependency lock.
-   Unit tests cover the new domain logic and edge cases.
-   Integration tests cover the real dependency boundary where
    applicable.
-   Failure and retry behavior is explicit.
-   Logs/metrics/traces are added for operationally important paths.
-   Configuration is validated and documented.
-   Security and tenant-isolation implications are reviewed.
-   OpenAPI is updated in the same PR if public API behavior changes.
-   Database migrations are backward-compatible and tested.
-   README and relevant architecture docs are updated.
-   No secrets, message bodies or unmasked phone numbers are introduced
    into logs.
-   The PR does not introduce unrelated refactors or speculative
    abstractions.

For every phase, update a short implementation record in
`docs/implementation-status.md` containing: phase, PR links, migrations
added, tests run, benchmark results where relevant, known limitations
and the next phase's prerequisites.

## 25. Instructions for the coding agent

When implementing this project with an AI coding agent:

1.  Give the agent this document and the full v1.0 architecture package.
2.  Ask it to implement **only the next incomplete phase or one PR from
    Section 20**.
3.  Require it to inspect the existing repository before changing files.
4.  Require a plan listing files to create/change, tests and risks
    before implementation.
5.  Do not allow it to skip acceptance criteria or silently change an
    approved architecture decision.
6.  Do not allow it to invent the pricing formula, Candoo TPS, provider
    idempotency guarantees or retention/legal rules.
7.  Require the agent to run tests and report exact commands/results.
8.  Require it to update `docs/implementation-status.md` and relevant
    docs.
9.  Review and merge the PR before starting the next one.
10. If an implementation detail conflicts with this document, stop and
    propose an ADR/change request rather than quietly changing the
    design.

For a fresh repository, execute PR 1 first. For an existing checkout,
consult `docs/implementation-status.md` and resume at the earliest open
acceptance or review gate.
