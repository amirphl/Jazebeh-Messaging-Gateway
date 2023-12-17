# Implementation status

## Phase 0 — Repository and engineering baseline

The C++23 executable supports `--version`. The Alpine build uses GCC 13.2.1, the system CMake 3.29.3 and a source build of the GoogleTest revision in `conan.lock`.

| Verification | Result |
|---|---|
| `conan install . --profile:all=conan/profiles/linux-gcc13 --lockfile=conan.lock --build='gtest/*'` | Restored the locked recipe and sources from an empty cache on Alpine 3.20.3. |
| `cmake --preset conan-release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON` and `cmake --build --preset conan-release` | Built the gateway and unit tests with GCC 13.2.1. |
| `ctest --preset conan-release --output-on-failure` | Passed two GoogleTest cases and a CLI contract test covering success, missing, unknown and extra arguments. |
| `./scripts/check-format.sh` and `./scripts/check-static-analysis.sh` | Passed with LLVM 18.1.6. |
| `./scripts/check-dependencies.sh` | Resolved the locked graph and found no known vulnerabilities in the Python build-tool requirements during the local audit. |

This phase has no database migrations or throughput benchmarks. The repository is hosted at `amirphl/Jazebeh-Messaging-Gateway`. Hosted run `49595474983` exposed the Alpine binary-compatibility, Kafka-initialization, and formatting failures addressed by the Phase 0 repair record below.

### Phase 0 baseline repair — 2026-12-16

Alpine CI and the documented pinned build now prepare the locked dependency graph and build every package from source, preventing glibc binaries from being selected for musl. `scripts/prepare-linux-dependencies.sh` replaces the locked util-linux recipe's dead `mirrors.edge.kernel.org` source URL with the equivalent `www.kernel.org` URL while retaining the pinned recipe revision and SHA-256. The external base-image preparation uses the same step. Integration CI now includes `kafka-init`. Static analysis uses LLVM's four-job driver without weakening checks. The dependency gate rejects missing graph nodes, and worker lease release honors the remaining shutdown budget.

| Verification | Result |
|---|---|
| Empty-cache Alpine dependency preparation, all-package source build, warnings-as-errors gateway build, `ctest --preset conan-release --output-on-failure`, and `--version` | All 40 configured tests passed in 34.58 seconds; the final repaired-source Alpine rerun passed 40/40 in 26.19 seconds and printed `jazebeh-gateway 0.2.0`. |
| `./scripts/check-format.sh` and `./scripts/check-static-analysis.sh build/Release` with LLVM 18 | Passed the complete 46-translation-unit analysis after correcting stdio, optional-access, cursor, environment-pointer, and reporting-call diagnostics. |
| `./scripts/check-dependencies.sh` | Rejected an unrestored graph with 19 missing packages; passed with the restored Alpine graph and reported no known vulnerabilities in Python build tools. |
| Fresh `jazebeh-phase0-ci` Compose project with `postgres kafka kafka-init redis mock-candoo otel-collector`, followed by the five-test dependency selection | All five tests passed, including the complete worker lifecycle. |
| `process.roles` and refund-worker shutdown regression checks | The unavailable-database shutdown failure was reproduced, fixed, and all seven roles passed in 27.31 seconds. |
| Full native `ctest --preset conan-release --output-on-failure` | All 46 tests passed in 253.13 seconds without competing workloads, including API acceptance, archive reporting, Candoo contracts, and the complete worker lifecycle. |
| Packaged image and `./scripts/dev/up.sh --no-build` followed by `python3 scripts/dev/smoke.py` | Final source built into the pinned image; the Bash 3.2 no-build path and invalid-argument check passed; all seven roles were live/ready and the sample returned a trace ID. |
| OpenAPI validation and workflow tests | Valid document; compatibility detection and exact-spec Swagger publication passed. |
| Hosted run `49595474983` | Pre-repair run failed as recorded above; this local branch has not been published for a replacement hosted run. |

This repair adds no migration and runs no throughput benchmark.


## Phase 1 — Local runtime foundation

### Phase 1 consistency review — 2026-12-16

Re-audited the local dependency stack, seven independent roles, typed configuration and overrides, startup validation, explicit contexts, structured logs, telemetry, health endpoints, and bounded shutdown. Fixed sensitive-metadata validation across case and `_`/`-` separator variants, including `api_key`, `api-key`, and `apikey`, and prevented metadata from replacing every structured log field. Expanded the redaction regression to prove that plain, `+`-prefixed, and `00`-prefixed Iranian recipients are all masked. No API, configuration schema, migration, or runtime-role changes were needed.

| Verification | Result |
|---|---|
| Focused metadata and recipient tests | Two metadata tests failed before the fix; all three focused tests passed afterward. The expanded recipient assertion confirmed existing masking behavior. |
| Full native `ctest --preset conan-release --output-on-failure` | All 47 tests passed in 223.99 seconds after the review fix, including every role, real dependency workflows, archive reporting, and the complete worker lifecycle. |
| `./scripts/check-format.sh` and `./scripts/check-static-analysis.sh build/Release` with LLVM 18 | Passed the complete 46-translation-unit quality gate after the final metadata changes. |
| Packaged `./scripts/dev/up.sh --no-build` and `python3 scripts/dev/smoke.py` | All seven roles were live/ready and the sample returned a trace ID. Collector logs confirmed exported traces and metrics. |

### Earlier Phase 1 verification

Implemented the seven-role C++23 runtime, typed TOML with environment overrides and production validation, explicit operation/job contexts, redacted JSON logs, OTLP traces and metrics, real PostgreSQL/Kafka/Redis health probes, and bounded graceful shutdown. Added the Compose dependency stack, deterministic Candoo mock, native/Compose developer commands, and redacted configuration diagnostics. No public customer API or database migration was added.

| Verification | Result |
|---|---|
| `conan install . --profile:all=conan/profiles/local-gcc16 --lockfile=conan.lock --build=missing` | Resolved the committed lockfile and built all Phase 1 dependencies successfully. |
| Locked graph validation with `conan/profiles/linux-gcc13` and `conan/profiles/local-gcc16` | Both profiles accepted the same lockfile; CI builds with system CMake to remain compatible with musl/Alpine. |
| `cmake --build --preset conan-release --parallel 6` with `CMAKE_COMPILE_WARNING_AS_ERROR=ON` | Built the gateway and tests with GCC 16.2.1 without warnings. |
| `ctest --preset conan-release --output-on-failure` | Passed all 24 tests: configuration precedence/validation, secrets/redaction, asynchronous cancellation/deadlines, bounded draining, CLI, mock determinism, and independent startup/shutdown of all seven roles. |
| `./scripts/check-format.sh` | Passed with clang-format 23.1.5. |
| `./scripts/check-static-analysis.sh build/Release` | Passed with clang-tidy 23.1.5. |
| `./scripts/check-dependencies.sh` | Validated the restored locked graph offline and reported no known vulnerabilities in Python build tools. |
| `docker compose -f deploy/compose/development.yml config --quiet` and `./scripts/dev/up-dependencies.sh` | Compose validated; PostgreSQL, KRaft Kafka, Redis, mock Candoo, and OTLP Collector became healthy without building the gateway image. |
| Native API against real dependencies | `/health/ready` returned 200 with passing PostgreSQL, Kafka, and Redis checks. `/internal/runtime/sample` returned request/correlation/trace IDs and logged controller/application stages with the same trace ID. |
| OTLP export | Collector logs confirmed exported traces and metrics. |
| Redis failure injection | Stopping Redis changed readiness to 503 with only Redis failing; liveness remained 200. Restarting Redis restored readiness to 200. |
| SIGTERM | Native API drained, flushed telemetry, logged `process stopped`, and exited with code 0. |

Known limitations: worker loops currently emit heartbeats only; persistent SQL pools, migrations, leases backed by PostgreSQL, tenant identity, finance, outbox/Kafka workflows, and Candoo submission belong to their later phases. The gateway Docker image and remote GitHub Actions were not run, as requested for local work. Alpine/GCC 13 and remote CI remain required before merge. No throughput benchmark is relevant to this phase.

Phase 2 prerequisites are ordered expand/contract migrations, a migration lock, schema ownership, a single bounded database connection budget, transaction helpers, rollback/compatibility tests, and pool observability.

### Working-tree verification on 2026-12-14

The Phase 1 checks below cover the working tree reviewed on that date, which also included preliminary later-phase code. Worker roles still ran heartbeat loops. The later-phase code required its own acceptance review.

| Check | Result |
|---|---|
| `.venv/bin/cmake --preset conan-release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON -DJAZEBEH_ENABLE_DEPENDENCY_TESTS=ON` and `.venv/bin/cmake --build --preset conan-release --parallel 4` | Native GCC 16.2.1 release build succeeded. |
| `.venv/bin/ctest --preset conan-release --output-on-failure` | 36 tests passed, including all seven processes, interrupted health polling, migration rollback, filtered/unfiltered admin audit queries, ledger pagination, idempotent API acceptance, and authenticated database readiness with the configured database unavailable. |
| Pinned LLVM 18 clang-format dry run over `src` and `tests` | Passed. |
| `./scripts/check-static-analysis.sh build/Release` and `clang-tidy -p build/Release src/adapters/postgresql.cpp src/application/identity_service.cpp` | The full LLVM 23 pass identified a remaining missing `[[nodiscard]]` annotation. After correction, the affected translation units passed the targeted recheck. |
| Seven native roles against the running Compose dependencies, checked with `scripts/dev/smoke.py` | All seven passed liveness and readiness, the sample returned a trace ID, and all exited successfully on SIGTERM. |
| `docker compose -f deploy/compose/development.yml config --quiet` | Passed. Each role’s health probe uses its configured listener port. Local startup waits for readiness. |
| `.venv/bin/conan graph info . --profile:all=conan/profiles/local-gcc16 --lockfile=conan.lock --no-remote --format=json --out-file=build/dependency-graph.json` | Resolved the locked native graph from the local cache. |
| `docker build -f deploy/runtime/Dockerfile -t jazebeh-gateway:phase1-verification .` | Blocked fetching the Alpine package indexes. The packaged binary and full seven-container startup still require verification. |

This review added no migration. Existing working-tree migrations V001–V005 cover schemas, identity/finance, messaging/integration, reporting/archive and financial functions. No production benchmark was run. Subsequent phase records document their own prerequisites, migrations and test evidence.

## Phase 2 — Database foundation review — 2026-12-16

Reviewed ordered/checksummed migrations, advisory locking, rollback, bounded Drogon pools, transaction helpers, session timeouts, query metrics, tenant foreign keys, and monthly message/provider partitioning. Updated the undeployed initial `V003` schema with composite registry/tenant and tenant/sender foreign keys for outbound and inbound messages. No new migration was added because there is no deployed database requiring an upgrade path; local databases created with the earlier `V003` checksum must be recreated through the documented development reset workflow.

Made `scripts/db-migrate.sh` and `scripts/migration-status.sh` executable and fixed empty-array expansion on Bash 3.2. Verified status against a fresh database and dry-run migration output without changing the existing development database.

| Verification | Result |
|---|---|
| `ctest --preset conan-release --output-on-failure -R '^database[.]workflows$'` | Passed fresh/incremental migration, concurrent lock, rollback, checksum, and all existing workflows; cross-tenant registry, outbound-sender, and inbound-sender inserts are rejected. Each new constraint was also covered by a failing-before/passing-after check. |
| Migration scripts on macOS Bash 3.2 | Executable entry points passed syntax checks; fresh-database status and migration dry-run completed successfully. |
| Full native `ctest --preset conan-release --output-on-failure` | All 47 tests passed in 295.14 seconds, including pool contention/rollback, API acceptance, archive reporting, and the complete worker lifecycle. |
| Packaged migrations and runtime | Container `migrate` and `migration-status` applied/verified V001–V011 in a fresh database; all seven Compose roles passed smoke checks and the sample returned a trace ID. |

No throughput benchmark is relevant to this review. Phase 3 prerequisites remain the existing tenant/API-key/scope/sender/provider-binding implementation and its isolation and revocation tests.

## Phase 3 — Tenant identity, authorization and admin CLI review — 2026-12-17

Reviewed tenant CRUD/disablement, multiple salted scrypt API keys, immediate revocation, rotation, expiry, last-used metadata, scopes, sender assignment, preferred provider binding, rate configuration, and immutable audit attribution. Fixed `sender-revoke` so a missing or cross-tenant assignment returns `sender_assignment_not_found` and creates no audit record instead of reporting a mutation that never occurred. Valid revocation and reassignment remain supported and audited. No migration or public API change was needed.

| Verification | Result |
|---|---|
| Real PostgreSQL sender revocation workflow | The regression test failed before the fix because revocation returned status 0 and false success; after the fix, revocation fails with a clear diagnostic and no audit record. Valid revocation, operator/reason attribution, and reassignment passed. |
| Full native `ctest --preset conan-release --output-on-failure` | All 47 tests passed in 226.80 seconds, including identity, tenant isolation, financial, archive, and worker workflows. |
| Pinned formatting and identity clang-tidy | Passed the repository formatting gate and the changed identity translation unit. |
| Packaged admin and runtime smoke | Containerized `sender-revoke` rejected a missing assignment with the expected diagnostic; all seven roles were live/ready and the sample returned a trace ID. |

No throughput benchmark is relevant to this review. Phase 4 prerequisites remain the wallet/ledger schema and dedicated pricing, overflow, idempotency, reconciliation, and financial authorization review.

## Phase 4 — Financial core consistency review — 2026-12-17

Reviewed integer wallet/ledger posting, balanced journals, same-transaction projections, operation-specific money movement, idempotent top-ups and message finalization, checked pricing arithmetic and ambiguity handling, immutable price snapshots, cursor pagination, and consistent reconciliation. Fixed ledger cursors that contained valid Base64URL/JSON but invalid UUID or timestamp values: they now return `400 invalid_cursor` instead of reaching PostgreSQL and returning `503 database_unavailable`. Extracted the existing RFC 3339 validator into a shared domain helper used by both ledger and report cursors. No migration or public contract change was needed.

| Verification | Result |
|---|---|
| Ledger cursor regressions through the real API and PostgreSQL | Invalid entry IDs and timestamps each returned 503 before the fix and return 400 afterward; valid cursor paging still passes. |
| Full native `ctest --preset conan-release --output-on-failure` | All 47 tests passed in 262.85 seconds, including migrations, financial invariants, API acceptance, archive reporting, Candoo contracts, and the complete worker lifecycle. |
| Changed C++ files with LLVM 23.1.6 clang-format | Passed. The repository-wide local run additionally reports an existing formatting violation in `src/adapters/filesystem_archive.cpp:248`; that file was not changed by this review. |
| Changed translation units with LLVM 23.1.6 clang-tidy | Passed. The complete 47-file local run additionally reports existing findings in `src/domain/context.cpp:89` and three `noexcept` dependency checks in `src/adapters/dependency_checks.cpp`; those files were not changed by this review. |
| OpenAPI validation and workflow | Valid contract; compatibility detection and exact-spec Swagger publication passed. |

No throughput benchmark is relevant to this review. Phase 5 prerequisites remain the existing scoped customer API, trusted-proxy handling, fail-closed Redis rate limits, and contract/security integration coverage.

## Phases 1–3 consistency review — 2026-12-15

Completed the local acceptance review for runtime, database, and tenant identity. Fixed macOS/POSIX process startup and shutdown portability, malformed request-ID handling, SQL placeholder rewriting inside comments and dollar-quoted bodies, detection of missing applied migrations, API-key scope listings, and unsafe SQL text in worker logs. Fixed integration regressions exposed by the same suite: Candoo status request serialization, ambiguous release-journal SQL, provider-response validation, and refund schedule test timing.

| Verification | Result |
|---|---|
| `cmake --preset conan-release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON -DBUILD_TESTING=ON -DJAZEBEH_ENABLE_DEPENDENCY_TESTS=ON` and `cmake --build --preset conan-release --parallel 4` | AppleClang 17 native release build passed with warnings as errors. |
| `ctest --preset conan-release --output-on-failure` | All 43 tests passed, including every role, configuration/context, pool bounds/rollback, migration upgrade/lock/checksum/rollback, tenant isolation, key rotation/revocation/expiry/scopes, and full worker lifecycle. |
| Changed C++ translation units with LLVM 23 `clang-tidy` and all changed C++ files with `clang-format --dry-run --Werror` | Passed. The repository wrapper scripts require Bash 4+ for `globstar`; direct tool invocation was used on macOS's Bash 3.2. |
| `docker compose -f deploy/compose/development.yml build api` | Pinned Alpine/GCC 13.2.1 build passed with the committed Conan lockfile and warnings as errors. |
| Container admin `migrate`, seven-role `up`, and `python3 scripts/dev/smoke.py` | V001–V006 applied; all seven roles became healthy; liveness/readiness/version/sample trace checks passed. |

No migration was added and no benchmark is relevant to these phases. Existing V001–V006 remain unchanged. Phase 3 now exposes scopes in `api-key-list`, while plaintext credentials are returned only by create/rotate. Revocation, expiry, tenant disablement, sender isolation, provider binding, rate configuration, and operator/reason audit behavior are covered by real PostgreSQL/API integration tests.

Phase 4 prerequisites are the already-present wallet/ledger schema plus its own dedicated pricing, overflow, idempotency, reconciliation, and financial authorization review. Later-phase worker fixes listed above were necessary to keep the repository-wide verification suite green.

## Phase 4 — Financial core review — 2026-12-15

Follow-up audit: the verification below describes the earlier V007 review, not a guarantee of database privilege isolation. V008 adds deferred journal/projection consistency checks, immutable price snapshots, one terminal financial operation per allocated message, and a bound on total wallet value. Reconciliation uses a consistent snapshot and checks allocations. Pricing rejects ambiguous matching rules. V008's deferred projection checks scan the tenant's ledger, so production-scale write performance must be measured. Application and migration database credentials currently share broad database privileges; a caller able to forge balanced journals and corresponding wallet changes can bypass the intended posting interface. Separate restricted runtime roles and a privileged posting interface remain necessary before treating the ledger as protected from arbitrary SQL by the application role. Existing data should be reconciled before applying V008; duplicate terminal operations make the new unique index fail.

Verified the single-wallet/three-account model, integer Toman arithmetic, immutable balanced journals, same-transaction wallet projection, replaceable database/deterministic pricing policies, price snapshots, audited confirmed top-ups, idempotent reservation/settlement/release/refund operations, and reconciliation command.

Added migration `V007__financial_invariants.sql`. It enforces operation-specific money movement, validates message identity for message operations, and includes message identity in idempotency replay checks. Deterministic pricing now rejects non-positive segment counts. Pricing-rule creation uses a transaction-scoped advisory lock so concurrent commands cannot create overlapping rules. Reconciliation now reports journals without entries. Integration tests use isolated Kafka consumer groups to prevent a running development stack from consuming test events.

| Verification | Result |
|---|---|
| Deterministic pricing regression test | Zero segments failed before the fix; valid quotes, invalid segments, and multiplication overflow now pass. |
| Real PostgreSQL financial workflows | Confirmed top-up confirmation and conflicting replay rejection; one wallet and three accounts per tenant; balanced journals; operation-shape rejection; idempotent reservation/settlement/release/refund; projection equals ledger-derived balances; `BIGINT` overflow rollback; direct wallet update and journal mutation rejection; reconciliation of empty journals. |
| API financial acceptance | Missing pricing rules return 422 with no message or reservation; later tariff changes leave accepted quote/version/breakdown snapshots unchanged and affect subsequent quotes; concurrent pricing-rule creation permits only one rule. |
| `ctest --preset conan-release --output-on-failure` | All 43 tests passed, including the complete API and worker settlement/refund lifecycle. |
| Changed C++ formatting and LLVM 23 static analysis | Passed. |
| `docker compose -f deploy/compose/development.yml build api` | Pinned Alpine/GCC 13.2.1 build passed with the committed lockfile and warnings as errors. |
| Container migration and smoke test | V001–V007 applied; all seven roles became healthy and the traced sample request passed. |

No real business tariff was introduced; tests use explicit deterministic values only. No throughput benchmark is relevant to this phase. Phase 5 prerequisites are the finalized OpenAPI contract, scoped authentication middleware, trusted-proxy handling, distributed fail-closed Redis limits, and contract/rate-limit integration coverage.

## Phase 5 — Customer API contract, authentication and rate limiting review — 2026-12-17

Verified the canonical OpenAPI 3.1 contract, exact implemented route/scope parity, byte-identical raw YAML, Swagger UI loading that same document, scoped API-key authentication, tenant isolation, RFC 9457 problem responses, stable request IDs, required idempotency headers, request body and public batch bounds, trusted-forwarded-chain handling, distributed per-key/per-IP limits, rate-limit headers, and fail-closed Redis behavior. Expanded the real API acceptance test to prove exact served documentation, rejection of a 1,001-item batch without an idempotency record, and the 503 problem code/Retry-After response during Redis outage. No implementation mismatch was found, so no production code, migration, or public contract change was needed.

| Verification | Result |
|---|---|
| OpenAPI validation and workflow plus Compose configuration | Valid document; implemented route/scope set exactly matches the contract; compatibility detection and exact-spec Swagger publication passed; Compose configuration passed. The compatibility checker remains the documented partial OpenAPI diff, with synthetic removed-path, tightened-schema, added-required-field, required-parameter, and response-schema cases covered. |
| Authentication, authorization and isolation through the real API/PostgreSQL | Invalid, revoked, expired and disabled-tenant credentials were rejected; missing scopes and cross-tenant access were rejected; rotation and scoped access behaved as documented. |
| Two-process Redis limits and trusted proxies | Per-key and per-IP limits applied across two API processes; per-IP limiting preceded authentication; forwarded headers were ignored from untrusted peers and the trusted end of forwarded chains was selected; allowed and 429 responses had the documented headers and second-based Retry-After. |
| Bounds, documentation and failure behavior | Oversized bodies returned the documented empty 413; 1,001-item batches returned 422 without an idempotency record; served YAML was byte-identical and Swagger referenced it; Redis outage returned 503 `rate_limiter_unavailable` with problem JSON and Retry-After. |
| Full native `ctest --preset conan-release --output-on-failure` | All 47 tests passed in 203.02 seconds, including the expanded API acceptance suite and all later-phase regression workflows. |

No throughput benchmark is relevant to this review. Phase 6 prerequisites remain durable idempotent acceptance, all-or-nothing batch reservation, transactional message/allocation/outbox persistence, and crash-window verification. Hosted execution of the OpenAPI CI job remains an external CI observation gate.

## Phase 6 — Durable message acceptance review — 2026-12-17

Verified provider-neutral message DTOs/states, recipient normalization, assigned-sender and tenant permission checks, message types and delivery options, UTF-8/character/byte constraints and segment calculation, single/batch acceptance, stable per-item client IDs, canonical request hashes, idempotent responses, aggregate wallet reservation, immutable pricing snapshots, per-message allocations, acceptance audit records, and transactional outbox events. `MessageService` has no provider dependency, so acceptance cannot make a provider HTTP call inside its database transaction.

Expanded the real API/PostgreSQL suite to cover canonical equivalent retries with normalized recipients and explicit default delivery options, duplicate client IDs under a different idempotency key, two concurrent first-time requests with one key, exact persisted batch responses and financial/outbox/audit effects, and absence of all durable effects for invalid or underfunded batches. Replaced the prior post-success crash check with a committed-response-loss window: the client leaves the socket unread, the committed response is observed in PostgreSQL, the API is killed, and replay returns the exact stored response with one message/reservation/allocation/audit/outbox effect. The existing before-commit lock-window test continues to prove full rollback. No Phase 6 implementation mismatch was found, so no production code, migration, or public contract change was needed.

| Verification | Result |
|---|---|
| Validation and pricing | Existing unit/API cases passed for Iranian recipient normalization, GSM-7/UCS-2 segmentation, invalid UTF-8/emoji/oversize bodies, supported message types and bounded provider delivery options, assigned senders, missing pricing, overflow, and immutable quote/version/breakdown snapshots. |
| Idempotency and concurrency | Identical and canonically equivalent retries returned the original 202; changed payloads and duplicate client IDs returned 409; two concurrent first-time requests returned one identical stored response and created exactly one message, reservation, allocation, audit, and outbox event. |
| Batch atomicity and durable records | Accepted batches persisted their exact response, 50-Toman aggregate reservation, two 25-Toman allocations, two submit events, and one audit record. Invalid and underfunded batches created no idempotency, registry, message, reservation, allocation, or outbox effects; the oversized batch was rejected before transaction creation and left no idempotency record. |
| Crash windows | Killing the API while acceptance waited before the wallet write left no partial effects. Killing it after the committed response became visible, with the client response unread, preserved exactly one durable effect and replayed the original response. No provider attempt was created by acceptance. |
| Full native `ctest --preset conan-release --output-on-failure` | All 47 tests passed in 231.94 seconds, including the expanded API acceptance suite and all worker, financial, reporting, archive, and Candoo regressions. |

No throughput benchmark is relevant to this review. Phase 7 prerequisites remain explicit Kafka topic operation, delivery-callback outbox marking, transactional inbox deduplication, bounded leases/recovery, singleton activation, and duplicate/crash-window verification.

## Phases 5–6 — Customer API and durable acceptance review — 2026-12-15

Follow-up fixes enforce per-IP limits before authentication, select the client address from the trusted end of a forwarded chain, reject out-of-range delivery-option integers, and allow supported SMS whitespace. Report queries now qualify joined columns, handle absent timestamps, enforce the configured range, and avoid counting archived copies that are still present in hot storage. PostgreSQL interval multipliers in the reporting and worker paths are explicitly typed so configured delays are preserved. Provider rate-limiter failures before HTTP submission are retryable. Contract compatibility checks now cover added required request fields and response schema changes, but remain a partial compatibility checker rather than a complete OpenAPI diff.

Finalized `openapi/openapi-v1.yaml` as OpenAPI 3.1.0 and aligned routes, scopes, request defaults, response availability errors, timestamps, rate-limit headers, and body-limit behavior with the implementation. Added `scripts/check-openapi.py` for schema validation, compatibility checks, and exact-spec Swagger publication, plus `tests/contract/openapi_workflow.py`. CI now has a dedicated OpenAPI job that validates the contract, tests breaking-change detection, compares with the latest `v*` release tag or PR base, and publishes a Swagger artifact.

Fixed Redis retry delay units: Lua milliseconds are now rounded up to seconds for `Retry-After`. Protected responses now include `X-RateLimit-Limit` and `X-RateLimit-Remaining` on allowed and rejected requests. Wallet/ledger timestamps use RFC 3339. Framework-generated errors use problem-json where Drogon invokes the application error handler; parser-level oversized bodies retain Drogon's empty 413 and the contract documents that behavior.

No migration was added in these phases. V007 from Phase 4 remains part of fresh/upgrade acceptance tests.

| Verification | Result |
|---|---|
| OpenAPI validation/workflow tests | Valid OpenAPI 3.1.0 document; implemented route/scope set exactly matches the contract; synthetic removed-path and tightened-schema changes are detected; generated Swagger artifact contains byte-identical YAML. |
| Two-process API security/limits | Invalid/revoked/expired keys, missing scopes and cross-tenant access rejected; per-key and per-IP limits enforced across two API processes; spoofed forwarding ignored for untrusted peers and honored for configured localhost proxy; Redis outage returns 503. |
| Durable acceptance | Same payload/key replays original 202; changed payload returns 409; invalid and underfunded batches leave no partial effects; missing pricing rejects without reservation; after-commit crash preserves message/allocation/outbox and replay; no provider attempts occur in acceptance. |
| Before-commit fault injection | A wallet row lock held acceptance before commit; the API was killed while waiting; after releasing the lock, no idempotency request, message, reservation, or additional outbox row existed. |
| `ctest --preset conan-release --output-on-failure` | All 43 tests passed, including the expanded API acceptance test and complete worker lifecycle. |
| Formatting/static analysis and pinned GCC 13 image | Changed C++ checks passed; locked Alpine/GCC 13.2.1 image built with warnings as errors. |
| Compose contract/runtime smoke | All seven roles healthy; raw served YAML is byte-identical to the canonical file; `/docs` loads that file; trace smoke passed. |

No throughput benchmark is relevant to these phases. Phase 7 prerequisites are explicit Kafka topic operation, delivery-callback outbox marking, transactional inbox deduplication, bounded leases/recovery, singleton activation, and duplicate/crash-window verification. Hosted execution of the new OpenAPI CI job remains an external gate until a remote is configured.

## Phase 7 — Kafka, outbox/inbox and worker runtime consistency review — 2026-12-17

Reverified explicit topic provisioning, disabled automatic creation, 12-partition message-ID-keyed events, validated idempotent `acks=all` production, short-leased `FOR UPDATE SKIP LOCKED` outbox claims with per-key/event-type predecessor checks, delivery-callback completion, database marking, inbox uniqueness, database-first transitions, and post-commit offset handling. Reviewed bounded single-thread worker iterations, stale-lease recovery, ambiguous submitting-message recovery, operator-visible dead letters with Kafka coordinates, unpublished/queued age metrics, and PostgreSQL singleton leases for scheduled refund/inbound work. Event payloads remain limited to IDs and small tracing/timestamp metadata. No implementation mismatch was found, so no production code, migration, test, or public contract change was needed in this review.

| Verification | Result |
|---|---|
| Live Kafka topic inspection | `jazebeh.message.submit`, `jazebeh.message.status.changed`, and `jazebeh.integration.dead-letter` each reported 12 partitions and one replica. Development Compose disables automatic topic creation; the provisioning script and CI create all three explicitly. |
| Focused `worker.lifecycle` against real PostgreSQL/Kafka/Redis and mock Candoo | Passed in 162.51 seconds. Covered failed-inbox retry before later offsets, Kafka outage without loss or attempt-capped dead lettering, delayed recovery, duplicate publication/inbox deduplication without another provider attempt, malformed-event dead letters with coordinates, expired leases, two refund workers with one active owner, backlog metrics, and safe event payloads. |
| Crash/replay semantics | Code review confirmed business commit precedes offset commit. Republishing an acknowledged submit event exercised the post-ack/pre-mark replay equivalent; inbox uniqueness prevented another provider attempt or financial effect. Failed database processing sought back to the failing offset and blocked later events until recovery. |
| Full native `ctest --preset conan-release --output-on-failure` | All 47 tests passed in 226.72 seconds, including the complete worker lifecycle and all API, migration, finance, reporting, archive, and Candoo regressions. |

No throughput benchmark was run; partition count remains 12 pending measured capacity testing. Phase 8 prerequisites remain sandbox-verified Candoo request shapes, contractual global message/request limits, bounded batching, safe retry/circuit behavior, and ambiguous-submission reconciliation.

## Phase 7 — Kafka, outbox/inbox and worker runtime review — 2026-12-15

Follow-up: V009 records Kafka coordinates for malformed-event dead letters and indexes pending events. The relay retries broker failures without an attempt cap, records attempts when sending begins, and includes previously dead-lettered rows in backlog metrics. Consumers seek back after failed processing and rejoin from committed offsets if seeking fails; recovery no longer queues accepted messages before their inbox event. Refund processing drains bounded batches and fences writes with the singleton lease row, and unresolved submissions enter manual review after the configured reconciliation age while funds remain reserved. Kafka readiness checks required topics; `scripts/provision-kafka-topics.sh` provisions them. Previously dead-lettered outbox records require operator review before retry. The per-key ordering check cannot provide cross-topic ordering or prevent an older delivery from arriving late after an uncertain acknowledgement; consumers must deduplicate.

Reverified all Phase 6 durable acceptance and crash-window gates as prerequisites. Reviewed explicit 12-partition KRaft topics with automatic creation disabled, message-ID partition keys, short-leased `FOR UPDATE SKIP LOCKED` outbox claims, idempotent `acks=all` production with delivery callbacks, database-first inbox transitions and offset commits, bounded single-thread worker loops and batch claims, dead letters, stale-lease recovery, and singleton refund/inbound leases.

Added operator-observable `oldest_unpublished_age_seconds` and `oldest_queued_age_seconds` metrics to `integration.worker_metrics`, complementing the existing unpublished and queued counts. No migration was required. Expanded the real worker lifecycle integration test and enabled it in hosted CI's dependency-test selection.

| Verification | Result |
|---|---|
| Kafka outage | An outbox relay configured with an unavailable broker recorded delivery failure without publishing or losing the committed outbox/message; a healthy relay later published it and submission proceeded. |
| Duplicate/replay windows | Republishing an already-acknowledged event exercised the post-ack/pre-mark crash equivalent; consumer inbox deduplication produced no additional provider attempt or financial effect. DB-commit-before-offset ordering remains explicit in `InboxService`. |
| Lease recovery and singleton activation | An expired message lease was cleared without duplicating settlement; two concurrent refund-worker processes retained one role lease with one active owner. |
| Failure visibility | A malformed event was dead-lettered with `invalid_event` and its offset committed; event payloads were verified to contain only IDs/small tracing metadata, with no body, recipient, sender number, or API key. |
| Backlog observability | Tests verified zero unpublished backlog after relay plus populated unpublished/oldest-unpublished and queued/oldest-queued metrics. |
| `ctest --preset conan-release --output-on-failure` | All 43 tests passed, including the expanded approximately 98-second worker lifecycle and all Phase 6 API crash/atomicity tests. |
| Static analysis, formatting, and container runtime | Changed translation units passed LLVM 23 checks; pinned Alpine/GCC 13.2.1 image built; all seven Compose roles passed health and trace smoke checks. |

No throughput benchmark was run; partition count remains 12 pending measured capacity testing. Phase 8 prerequisites are sandbox-verified Candoo request shapes, contractual global message/request limits, bounded batching, safe retry/circuit behavior, and ambiguous-submission reconciliation.

## Phase 8 — Candoo SMS submission adapter review — 2026-12-15

Follow-up: provider admission now uses a shared Redis rolling one-second window and checks limits after acquiring the HTTP connection permit. HTTP 408 and 5xx send responses are treated as ambiguous, and invalid or out-of-range provider message IDs and status integers are rejected. The limiter uses new Redis keys: stop all old submission, status, inbound, and admin processes before starting upgraded ones, since mixed versions use independent limiters. Local throttling and open-circuit outcomes consume the submission retry budget and eventually enter reserved manual review rather than becoming refundable failures; their retry-budget policy still requires production tuning. Submission batches now flush on the validated positive `batch_flush_ms` cadence. The sandbox runner includes invalid credentials and accepts `--verify-batch-100` for an explicitly authorized real 100-message batch; deterministic mocks retain fault-only cases. Local tests do not establish Candoo's actual response semantics, production limits, or sandbox behavior; those remain external gates.

Reviewed the capability-based submission/status/inbound ports, secret-file credentials, `/api/v3.0.1/send`, message type and provider delivery-option mapping, database-sequence customer IDs, 100-item batch ceiling, customer-ID response correlation, distinct transport/provider/handset outcomes, Redis-global limits, exponential full jitter, circuit state, and ambiguous reconciliation.

Added `tests/integration/candoo_contract.cpp` and `tests/contract/candoo_contract.py`, with deterministic mock execution in CTest/CI and an explicit sandbox runner for valid sends. The sandbox runner requires a key file, sender, recipient, and verified contractual message/request limits. No real sandbox request was made because those inputs were not supplied.

Fixed HTTP 401/403 handling so authentication failures are retryable instead of definitive message rejection. Open-circuit and Redis-limiter failures before transmission now remain retryable rather than becoming ambiguous. Replaced the shared libcurl easy handle with a bounded pool of independent reusable handles, matching configured in-flight concurrency safely.

Final consistency review: connection and deadline failures known to occur before transmission are retryable, while unexpected HTTP statuses and every transport failure after possible transmission are ambiguous. Submission requests require unique positive customer IDs and valid delivery options. Responses with unexpected or duplicate customer IDs, or duplicate provider message IDs, are ambiguous. Mixed batches retain per-item accepted/rejected/missing outcomes. The circuit breaker exposes closed/open/half-open state and admits only one half-open probe. Global-limit tests now also prove that denying either the message or request bucket consumes neither bucket.

| Verification | Result |
|---|---|
| Direct mock provider contract | Reversed responses correlated by `customerId`; 100-item batch accepted; 101 rejected locally; mixed accepted/rejected/missing outcomes preserved; provider rejection, 401, insufficient credit, and 429 distinguished; unexpected IDs/statuses, duplicate provider IDs, missing, malformed, unparseable, timeout, and lost responses returned ambiguous outcomes. |
| Pre-transmission failures | Connection refusal and an already-expired deadline returned retryable outcomes; duplicate customer IDs and invalid provider delivery options were rejected before HTTP. |
| Concurrency and connection reuse | Eight simultaneous submissions through one adapter passed using at most four configured in-flight requests and independent reusable handles. |
| Global Redis limits | Two independent clients concurrently consuming 60 messages against 100 messages/s produced exactly one admission; two clients against one request/s likewise produced exactly one admission. Denying either combined bucket consumed neither bucket. |
| End-to-end ambiguity safety | Existing worker lifecycle verified one provider attempt after timeout/loss, reconciliation through status lookup, and no blind resubmission. Provider `ACCEPTED` remains distinct from normalized handset `DELIVERED`. |
| `ctest --preset conan-release --output-on-failure` | All 46 tests passed, including direct Candoo adapter contracts, invalid credentials, mock server tests, global-limit tests, and the complete worker lifecycle with configured batch flushing. |
| Build/static/runtime checks | Changed C++ formatting and LLVM 23 analysis passed; pinned Alpine/GCC 13.2.1 image built; all seven Compose roles passed health and trace smoke checks. |

No migration or production limit was added. The production gate remains closed: real sending requires actual Candoo credentials and verified contractual messages/second and requests/second values. Sandbox execution remains an external verification gate. Phase 9 prerequisites are active/archive status behavior, observation persistence, verification windows, settlement/refund corrections, and tenant-isolated inbound paging.

## Phase 8 — Candoo SMS submission adapter re-verification — 2026-12-17

Re-reviewed the capability-based submission/status/inbound ports, secret-file credentials and redacted diagnostics, the `/api/v3.0.1/send` request shape, Jazebeh-to-Candoo message-type and delivery-option mapping, database-sequence customer IDs, the 100-item batch ceiling, customer-ID response correlation, transport/provider/handset outcome separation, the Redis rolling one-second message/request windows, the bounded in-flight permit and reusable-handle pool, batch flushing on the configured cadence, exponential full jitter, circuit state, and ambiguous timeout/loss reconciliation. No implementation mismatch was found, so no production code, migration, test, or public contract change was needed in this re-verification.

The local Conan cache contained a stale `libcurl` binary that had been compiled against a Homebrew OpenSSL 4.1.0 header set while linking Conan's OpenSSL 3.6.5, producing unresolved `ASN1_STRING_get_length` symbols. Rebuilding the Conan `libcurl` package against the pinned OpenSSL 3.6.5 headers restored a clean native build; this was an environment repair outside the repository and changed no source.

| Verification | Result |
|---|---|
| Direct mock provider contract (`candoo.contract`, `mock.candoo`) | Passed: reversed-response customer-ID correlation, 100-item acceptance, mixed accepted/rejected/missing outcomes, 401/insufficient-credit/429/404/500 distinction, unexpected/duplicate IDs and malformed/missing/unparseable/timeout/lost responses returned ambiguous outcomes, oversized status integers rejected. |
| Pre-transmission and concurrency behavior | Connection refusal and expired deadlines remained retryable; duplicate customer IDs and out-of-range delivery options rejected before HTTP; eight concurrent submissions completed through at most four in-flight independent handles. |
| Full native `ctest --preset conan-release --output-on-failure` | All 47 tests passed in 215.15 seconds, including the complete worker lifecycle (one provider attempt after timeout/loss with status reconciliation and no blind resubmission), API acceptance, migrations, finance, reporting, and archive regressions. |

No throughput benchmark was run; the production gate remains closed pending real Candoo credentials and verified contractual message/request limits. Authenticated sandbox execution remains an external verification gate.

## Phase 9 — Delivery status, inbound SMS and finance lifecycle — 2026-12-15

Implemented active status lookup by Candoo `customerId` and `messageId`, with `messageId` preferred once known and `customerId` retained for ambiguous submissions. Corrected archived customer lookup to `/api/v3.0.1/get-status-archive-customer-id/YYYY-MM-DD`; provider-message archive lookup uses `/api/v3.0.1/get-status-archive/YYYY-MM-DD`. The former incorrect customer path returned 404 in an unauthenticated live route probe, while the corrected path resolved to the status handler. Authenticated sandbox verification with known archived IDs remains an external gate because no Candoo credentials or archived identifiers were supplied.

Status polling now uses the provider-local submission date after 48 hours, persists local and provider observation timestamps plus raw status/code, rejects contradictory status/code mappings, keeps unknown and unresolved submissions reserved, and emits durable status events only for actual normalized-state changes. Terminal states remain pollable. A late correction after financial finalization appends its observation and moves the message to finance review without changing any existing journal.

Settlement remains transactionally linked to its allocation and unique per message. Retry exhaustion now enters manual review with funds reserved instead of becoming a refundable failure. The refund worker uses 100-row, single-tenant claims with `FOR UPDATE SKIP LOCKED`, and posts each tenant batch's journals, wallet projection, allocation links, and message financial states in one transaction. Refund eligibility uses a stable first-terminal timestamp, so repeated observations cannot restart the configured 72-hour window. Daily wallet/ledger/message reconciliation runs under the refund singleton lease and records its date, health, and discrepancy count; its first run no longer depends on host monotonic-clock uptime. Reconciliation additionally checks missing wallets, financial amounts, and allocation-to-journal links.

Inbound polling validates provider IDs and pagination, persists records/cursors atomically, maintains provider receive timestamps, and maps active service-number assignments to one tenant. The customer API supports tenant-scoped cursor pages, date range, service number and originator filters, validates timestamps/cursors, and reads only verified archive copies while excluding hot duplicates. No inbound webhook was added.

Added migration `V010__phase9_lifecycle.sql`: provider timestamp parsing, terminal-status timestamp, expanded status-claim index, and tenant-grouped refund-claim index. The migration is expand-only and passed fresh/upgrade migration tests.

| Verification | Result |
|---|---|
| `cmake --preset conan-release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON -DBUILD_TESTING=ON -DJAZEBEH_ENABLE_DEPENDENCY_TESTS=ON` and `cmake --build --preset conan-release --parallel 4` | Native release build passed with warnings as errors. |
| `ctest --preset conan-release --output-on-failure` | All 45 tests passed, including fresh/upgrade migrations, API acceptance, 10 direct Candoo contract cases, and the full worker lifecycle. |
| Status replay and late correction | Replayed delivered/failed observations created no second settlement/refund; a delivered-to-failed correction preserved the original settlement and produced finance review with no refund/release. |
| Reservation safety | `NOT FOUND`/unresolved submissions stayed reserved; retry exhaustion entered manual review; unexpected HTTP 404 remained retryable; only definitive pre-acceptance rejection released immediately. |
| Refund batching and age | Verified one refund after replay, one durable failed-status event, and an unchanged first-terminal timestamp after later polls. |
| Inbound isolation and filters | Two inbound records persisted with provider IDs; the owning tenant completed two cursor pages and filtered by service/originator; another tenant received an empty page. Malformed filters returned 400. |
| Daily reconciliation | Scheduled metrics recorded a healthy run with zero discrepancies; the final independent reconciliation was also healthy. |
| `./scripts/check-format.sh` | Passed. |
| Changed Phase 9 C++ translation units with clang-tidy | Passed after explicit provider-ID checks. The repository-wide run still reports pre-existing warnings in `filesystem_archive.cpp`, `context.cpp`, `main.cpp`, and the existing timezone code in `worker_service.cpp`. |
| `python scripts/check-openapi.py validate openapi/openapi-v1.yaml` and `python tests/contract/openapi_workflow.py` | Valid OpenAPI document; compatibility detector and exact-spec Swagger publication passed. |

Follow-up: the sandbox runner now accepts `--archive-date`, `--archive-customer-id`, and `--archive-message-id` together and runs both archived lookups with normalized-status assertions. Supplying only a subset is rejected. No authenticated archived-status request was made because the required external inputs were not supplied. The release build with warnings as errors, `candoo.contract`, the complete `worker.lifecycle`, formatting, and changed-test clang-tidy all passed after this addition.

No throughput benchmark was run. Phase 10 prerequisites are measured keyset/report query plans, hot/archive response parity, verified archive export before pruning, and retention approval. Authenticated Candoo archived-status behavior remains an external verification gate.

## Phase 9 — Delivery status, inbound SMS and finance lifecycle re-verification — 2026-12-18

Re-reviewed active status lookup by `customerId` and `messageId` (preferring `messageId` once known), archived lookup with the documented `get-status-archive-customer-id/YYYY-MM-DD` and `get-status-archive/YYYY-MM-DD` paths, provider-local archive-date selection after 48 hours, per-observation persistence with raw status/code and provider timestamp parsing, contradictory status/code rejection, configurable verification windows (15–120 minutes, default 60), independent polling interval, reserved-until-reconciled unknown submissions, durable `message.status.changed` events only for actual normalized-state changes, exactly-once settlement/refund/release through the `post_journal` allocation guard and the `journals_one_message_finalization` index, stable first-terminal timestamps, late-status-correction handling that appends an observation and moves finance to review without rewriting journals, tenant-grouped bounded refund claims under the singleton lease, daily wallet/ledger/message reconciliation, and tenant-isolated inbound persistence, cursor paging, and filters. No implementation mismatch was found, so no production code, migration, test, or public contract change was needed in this re-verification.

| Verification | Result |
|---|---|
| Full native `ctest --preset conan-release --output-on-failure` | All 47 tests passed in 235.56 seconds. |
| Focused `worker.lifecycle` (real PostgreSQL/Redis/Kafka and mock Candoo) | Passed in 225.81 seconds: replayed delivered/failed observations produced exactly one settlement and one refund; a delivered-to-failed correction preserved the original settlement journal and produced finance review with no refund/release; `NOT FOUND`/unresolved submissions stayed reserved and expired ambiguous submissions entered reserved manual review; only definitive pre-acceptance rejection released immediately; the first terminal timestamp was stable across later polls; inbound records persisted with provider IDs, the owning tenant completed two cursor pages with service/originator filters, another tenant received an empty page, and malformed filters returned 400; daily reconciliation recorded a healthy run with zero discrepancies. |
| API acceptance and archive regressions | `api.acceptance` and `archive.reporting` passed, including the hot/archive response-parity and verified-export checks exercised after the Phase 9 changes. |
| Load-induced flakiness | During re-verification the host reached a load average of ~59, which caused three timing-sensitive tests (`worker.lifecycle`, `api.acceptance`, `archive.reporting`) to fail transiently. Each passed when re-run individually and again in a clean full-suite run at normal load, confirming timing flakiness rather than a regression. |

No throughput benchmark was run. Authenticated Candoo archived-status behavior remains an external verification gate.

Follow-up: two worker-recovery inconsistencies were fixed. `recover_once` now clears stale leases for the terminal statuses `failed`, `blacklisted`, and `provider_rejected` in addition to the pre-terminal statuses it already handled, so a status worker that dies while holding a terminal message leaves no stale `lease_owner`. `recover_once` also now assigns a recovered `submitting` message its verification deadline from the configured `candoo.verification_minutes` instead of a hardcoded one hour; `HousekeepingService` receives `config.candoo.verification_minutes` for that purpose. `worker.lifecycle` now overrides the verification window to 120 minutes and adds two regression cases: a stale lease on a terminal message is recovered, and a worker that died mid-submission recovers into `submission_unknown` with a deadline matching the configured 120-minute window. No migration or public contract change was needed.

## Phase 10 — Reporting and archive — 2026-12-15

Reporting now uses keyset pagination over tenant/date/UUID, all approved filters, daily/weekly/monthly/custom-range summaries, and immutable settlement/refund journals for charge/refund amounts. Fixed optional `client_reference` and `body` serialization so values are JSON strings with the same hot/archive schema. Bodies remain null unless `include_body=true`. Only fully verified archive catalog entries are readable; current hot rows remain visible throughout export and verification. The daily worker refreshes daily/monthly rollups from ledger-linked amounts, and `reporting-refresh` remains available as an audited admin operation.

The initial archive target is one checksummed JSONL file per monthly partition on the configured off-server filesystem mount, with PostgreSQL archive tables used for transparent customer reads. Export runs in a repeatable-read snapshot with 1,000-row keyset batches and per-table source counts. A partition lease serializes jobs. Interrupted exports retain the previous completed file and all hot data. Verification deletes only unverified partial loads, commits bounded batches, checks the file header/trailer and per-table counts, and exposes rows only after representative message/summary queries pass. Repeating verification or export is idempotent and does not delete an existing verified copy.

Pruning requires the retention window and explicit approval, rechecks the JSONL checksum, loaded counts, representative queries, and current hot counts, then drops provider partitions before the referenced message partition in one transaction. Inbound rows are removed in that transaction; ledger journals, allocations, message registry, audit records, rollups, and the JSONL copy remain. Renamed archive storage returns an API error rather than an empty report.

Added migration `V011__reporting_archive_lifecycle.sql`: archive job leases, per-table counts and representative-query metadata, retained provider details/timestamps, report/export indexes, and ledger-linked rollup functions. Fresh and upgrade migrations passed.

| Verification | Result |
|---|---|
| Native release build with `CMAKE_COMPILE_WARNING_AS_ERROR=ON` | Passed. |
| `ctest --preset conan-release --output-on-failure` | All 46 tests passed, including the full Phase 9 worker lifecycle and the new Phase 10 archive suite. The provider-limit test now waits for prior workers' rolling window to expire before checking independent-client atomicity. |
| `archive.reporting` against real PostgreSQL, filesystem storage, API authentication, and financial journals | Passed 1,007-row export/load, an injected failure after the first committed batch, idempotent recovery/replay, checksum rejection at verification and pruning, dry-run/approval checks, and safe pruning. |
| Hot/archive API parity | Identical keyset pages and day/week/month/total responses before export, after verification, and after pruning; current-month hot data remained immediately available. |
| Financial and retention checks | Settlement/refund amounts came from journals; daily rollups retained 25 Toman charged/refunded values; ledger, registry, and audit records survived pruning. |
| Failure visibility | Corrupt loads remained invisible, hot data survived every failure, the archive file survived pruning, and renaming the archive table produced HTTP 503 rather than misleading empty reports. |
| Measured `EXPLAIN (ANALYZE, BUFFERS)` plans | Tenant keyset used index-only scans on every monthly child (three rows, 0.054 ms Append execution). Fully filtered reporting used the new provider/type/sender/status/client-reference index on every child (one row, 0.054 ms Append execution). The small fixture is a plan-shape check, not a capacity benchmark. |
| Changed Phase 10 C++ translation units with clang-tidy and `./scripts/check-format.sh` | Passed. |
| OpenAPI validation/workflow | Valid contract; compatibility detection and exact-spec Swagger publication passed. |

No production-scale benchmark was run. Phase 11 prerequisites are operational scheduling/runbooks, remote archive-mount backup and restore drills, deployment-time migration compatibility checks, and capacity testing on production-shaped partitions.

## Phase 10 — Reporting and archive re-verification — 2026-12-18

Re-reviewed keyset pagination over tenant/date/UUID, all report filters, day/week/month/total summaries, ledger-linked charge/refund amounts, default body omission with explicit `include_body`, hot/archive response parity, the `IMessageArchive` abstraction and archive catalog, bounded 1,000-row repeatable-read export, checksums and per-table counts, load/verify with representative queries, verified-only readability, resumable/idempotent jobs, and verified-and-approved pruning. Found and fixed one blocking defect: `provider.attempts` and `provider.status_observations` are partitioned by their own timestamps and can reference a message accepted in an earlier month (terminal messages remain pollable after settlement, and submission/verification can straddle a month boundary). Their foreign keys referenced `messaging.messages(id, accepted_at)`, so dropping an archived month's message partition raised `violates foreign key constraint` and rolled back pruning. Added `V012__archive_pruning_fk.sql`, which retargets both foreign keys to the permanent `messaging.message_registry(id)` that is retained after pruning.

`archive.reporting` now also inserts a current-month status observation and a current-month provider attempt that reference messages accepted in the archived month, proving pruning succeeds despite cross-month references; previously this failed with a foreign-key violation.

| Verification | Result |
|---|---|
| Empirical reproduction | Dropping a message partition with a later-month status observation referencing it raised `violates foreign key constraint "status_observations_message_id_message_accepted_at_fkey"` before the fix; after retargeting the foreign keys the drop succeeded and the later-month observation remained valid. |
| `archive.reporting` | Passed, including the new cross-month observation/attempt coverage: 1,007-row export/load, injected failure recovery, idempotent replay, checksum rejection, dry-run/approval, and safe pruning with cross-month references present. |
| Full native `ctest --preset conan-release --output-on-failure` | All 47 tests passed, including fresh/upgrade migrations with `V012`, the complete Phase 9 worker lifecycle, and all API, finance, reporting, archive, and Candoo regressions. |

No production-scale benchmark was run. Phase 11 prerequisites remain operational scheduling/runbooks, remote archive-mount backup and restore drills, deployment-time migration compatibility checks, and capacity testing on production-shaped partitions.

## Phase 11 — Production infrastructure and operations — 2026-12-18

Reviewed the production deployment surface against the Phase 11 spec: host bootstrap, data/observability Compose projects, TLS/SASL/ACL configuration, persistent volumes and resource limits, firewall allowlisting, backup and WAL archiving, blue-green app slots, HAProxy routing, singleton leases, and the required operational scripts. Implemented the missing pieces.

Added the missing operational scripts and their shared helpers: `scripts/register-app-node.sh`, `drain-app-node.sh`, `remove-app-node.sh`, `blue-green-deploy.sh`, `rollback.sh`, and `restore-test.sh`, plus `scripts/lib/inventory.py` (PyYAML reader/writer for `inventory/production.yaml`), `scripts/lib/haproxy.sh` (renders `deploy/haproxy.cfg` from the inventory), and `scripts/lib/remote.sh` (local/ssh execution with dry-run). Added `inventory/production.example.yaml`. `require_commands`/`require_environment` in `scripts/lib/operations.sh` now skip validation during `--dry-run` so dry-runs work from any machine.

Fixed the observability project: `compose/observability-production.yml` referenced configuration that did not exist. Added `deploy/observability/prometheus.yml`, `alertmanager.yml`, `loki.yml`, `tempo.yml`, `rules.yml`, and `deploy/otel-collector-production.yaml`, and exposed the collector Prometheus exporter on port 8889. `deploy-observability.sh` now only inspects `/proc/meminfo` for the real run.

The production PostgreSQL image includes pgBackRest, and its archive command pushes WAL directly to the mounted repository. `backup.sh` initializes the stanza and runs backups. `restore-test.sh` replays WAL in an isolated PostgreSQL container and fails on integrity violations. Added PostgreSQL and Redis Prometheus exporters.

Fixed the data-server firewall and slot binding: `deploy-data-server.sh` now opens the PostgreSQL/Kafka/Redis ports only to registered app egress IPs and approved admin/monitoring hosts, and the exporter ports only to the observability host. `compose/app-production.yml` API slots bind to `${APP_BIND_ADDRESS}` instead of `127.0.0.1` so a non-colocated HAProxy can reach them.

| Verification | Result |
|---|---|
| Script syntax | `bash -n` passed for every `scripts/**/*.sh`; `python3 -m py_compile` passed for `scripts/lib/inventory.py`. |
| Dry-run execution | `register-app-node`, `drain-app-node`, `remove-app-node`, `blue-green-deploy`, `rollback`, `restore-test`, `backup`, `deploy-data-server`, `deploy-observability`, and `health-check` all completed under `--dry-run` against the example inventory, including the single-node drain guard and HAProxy-host removal guard. |
| Compose validation | `docker compose config --quiet` passed for `app-production.yml`, `data-production.yml`, and `observability-production.yml`. |
| Full native `ctest --preset conan-release --output-on-failure` | All 47 tests passed (unchanged production code; no regression). |

Phase 11 remains an external operational gate: the scripts and Compose projects target Ubuntu 24.04 hosts with real credentials, certificates, DNS and firewall state, so live deployment, backup/restore drills, and blue-green switchover must be exercised on the production-shaped hosts. Kafka metrics still require a JMX exporter sidecar, which is documented as not yet included.

## Phase 12 — Performance, fault tolerance and production certification — 2026-12-18

Reviewed the Phase 12 test plan and fault-injection list against the repository. The fault-injection scenarios are already covered by the integration suites (API crash windows before/after commit, worker crash before/after transmission, lost Candoo response, Kafka outage and restart, Redis outage, duplicate/reordered events, expired leases, interrupted archive and checksum mismatch, and isolated backup restore), and the OTel metrics covered requests, jobs, dependency checks and DB duration. Two code-level gaps remained: admission backpressure was configured but never enforced, and API latency was recorded only as a counter attribute, not a histogram.

The periodic admission check closes new message acceptance when pending count, pending age, or outbox backlog reaches its configured limit. An unavailable check also closes new acceptance. The API resolves existing idempotency keys before applying the gate. Readiness reports admission status without removing otherwise healthy API backends from HAProxy. Disk and pool wait thresholds remain operational concerns.

Added an API request latency histogram (`jazebeh.http.duration`) for p50/p95/p99, and a load harness `tests/load/load_test.py` with `tests/load/README.md` documenting the progressive 1k/5k/10k/16.7k messages-per-second plan, many-tenant vs hot-wallet testing, batch/body-size variations, provider-egress testing, concurrent status/report/archive/refund load, peak and soak windows, and the metrics to correlate.

Added `tests/integration/admission.py` (registered as `admission` in CTest), which runs an API with `max_pending_messages=2` and verifies the first two messages are accepted, readiness stays available while admission closes and allows an idempotent replay, and the third message and a batch are rejected with `503 admission_closed` before any durable effect.

| Verification | Result |
|---|---|
| `admission` integration test | Covers admission closure, readiness, idempotent replay, and rejection without durable writes. |
| `api.acceptance` dependency snapshot | Checks that both PostgreSQL and admission report failure when the database is unavailable. |
| `process.roles` and unit tests | Covers health reporting when dependencies are unavailable. |
| Load harness | `python3 -m py_compile tests/load/load_test.py` passed; `--help` renders the documented options. |
| Full native `ctest --preset conan-release --output-on-failure` | All 48 tests passed in 272.86 seconds, including the new `admission` test and all prior phases. |

Phase 12 certification remains an external gate: the 1,000,000 messages/minute target, provider-egress limits, PostgreSQL restart and disk-near-full fault injections, blue-green switchover during worker activity, and the soak runs require production-shaped hardware, the Candoo sandbox, and real credentials.

## Phase 13 — Production launch — 2026-12-18

Reviewed the controlled-release steps against the repository. All required capabilities already exist: the Candoo sandbox runner (`tests/contract/candoo_contract.py --sandbox`, including `--verify-batch-100` and the archived-lookup options), the admin CLI (tenant/sender/key/pricing/wallet commands), blue-green deploy and rollback scripts, backpressure admission, the report/ledger customer API, and the OTel and `integration.worker_metrics` monitoring signals. The missing deliverable was the launch runbook itself.

Added `docs/production-launch.md`, a command-level runbook covering all twelve steps: sandbox contract tests, entering the contractual Candoo message/request limits, status/archive limit confirmation, pricing-rule application with business-owner verification, test tenant/sender/key creation, manual credit, a small SMS canary, acceptance/delivery/verification/settlement/refund verification, report and ledger checks, a gated canary before raising the admission limit, the monitoring table (outbox/queue age, provider limits, ambiguous submissions, reconciliation, disk, latency, backpressure), and rollback plus an incident-contact template. The runbook ends with the all-or-nothing launch-gate checklist and repeats the rule that high-volume traffic stays disabled until every gate passes.

Follow-up: the sandbox contract test hardcoded a 200 ms request timeout and 500 ms connect timeout tuned for the local mock, which are too short for a real HTTPS round-trip and would make the Phase 13 sandbox gate flaky. They are now read from `JAZEBEH_TEST_CANDOO_REQUEST_TIMEOUT_MS` and `JAZEBEH_TEST_CANDOO_CONNECT_TIMEOUT_MS` (defaulting to the mock values), and `tests/contract/candoo_contract.py` sets 10 s and 5 s for `--sandbox` runs. The sandbox-mode test filter was exercised against the local mock with the overrides and passed.

No production code or migration change was required. Live execution of the canary remains an external gate requiring the Candoo sandbox credentials, contractual limits, and the deployed production stack.

## Phase 14 — Post-v1 extensions — 2026-12-19

Phase 14 is an explicit post-v1 roadmap: each of its twelve items must be implemented as a separate, independently reviewed change after the core SMS gateway is stable. None of the twelve features (additional providers, routing/failover policies, customer webhooks, WebSocket subscriptions, inbound webhooks, messenger/media adapters, mixed channels, suppression/opt-out, HA migration) is implemented, and that is the intended state — building them now would contradict the sequencing in `implementation-order.md`.

Verified that every seam the roadmap depends on is already present and correct:

- Capability-based provider ports (`ISmsSubmissionProvider`, `IDeliveryStatusProvider`, `IInboundProvider`, `IProviderBalance`) in `src/ports/provider.hpp`, consumed only through interfaces by `SubmissionService`, `StatusService`, and `HousekeepingService`, so a second provider is a drop-in adapter (items 1–2).
- Provider-neutral `provider_id` on messages, per-provider pricing rules, and the `provider-bind` admin command, the substrate for routing policies and failover (items 3–4).
- Durable `message.status.changed` outbox events published to the 12-partition `jazebeh.message.status.changed` Kafka topic, exactly the stream future webhook/WebSocket consumers subscribe to without touching message-state logic (items 5–6).
- Inbound polling with provider IDs and tenant isolation, and the OpenAPI contract documents that inbound webhook ingestion is not part of v1 (item 7).
- Channel-neutral capability validation and suppression/opt-out rules are deliberately absent, as their business/legal/provider inputs have not been decided (items 10–11), and HA migration is deployment/infrastructure-only (item 12).

No production code, migration, or contract change was made or required. No half-implemented Phase 14 feature was found: the only `webhook` references are the Kafka delivery callback and the OpenAPI "not part of v1" note. Build and the 38 unit tests pass; the prior 48-test full-suite result remains current.

Phase 14 items remain deferred future work to be scheduled individually once production launch (Phase 13) completes.

## Phases 11–17 — Revised production target — 2026-12-21

The [roadmap](implementation-order.md) now targets one host and one production
Compose file. The December 18 deployment and test records above apply to the
earlier split-host layout. Phase 14 retains the product extensions. Phases 15–17
cover multi-server deployment and replication, fault tolerance and high availability,
and scalability respectively.

### Phase 11 — Unified single-host production file — 2026-12-21

Implemented the single-host production surface: `deploy/compose/production.yml`
(HAProxy on TCP 8443, one instance per gateway role, PostgreSQL with pgBackRest,
one KRaft SASL_SSL broker, Redis TLS/ACLs, PostgreSQL/Redis/node exporters and
lean Prometheus/Alertmanager/Grafana/OTel monitoring without Loki, Tempo or
Sentry). Supporting files: `deploy/haproxy-single.cfg` (8443 TLS termination and
`option forwardfor` with a pinned proxy address trusted by the API),
`deploy/otel-collector-single.yaml`, `deploy/observability/prometheus-single.yml`
(exporter scrape jobs), `deploy/postgres-init/01-create-application-role.sh`
(creates the `jazebeh_app` role with a SCRAM password from the mounted secret and
grants `CONNECT, CREATE` on the database), and `deploy/compose/production.env.example`.

Added the operational scripts: `scripts/check-host-resources.sh` (RAM/cores/SSD
against the 12 GB / 36 cores / 100 GB budget, with `--json` and `--warn-only`),
`scripts/preflight-deployment.sh` (resources, free HTTPS port, required secrets,
Compose and pinned HAProxy validation, plus `--verify-tls` chain/expiry/readiness
checks on 8443), and `scripts/single-host-release.sh` (pause ingress, drain roles,
record pending/ambiguous submissions, pull the pinned image, build the pgBackRest
PostgreSQL image, apply the migration once, start and verify each role, and
smoke-test the TLS edge; `--rollback` restores a previous image). `backup.sh` and
`restore-test.sh` now target `production.yml`; `health-check.sh --compose` checks
the seven roles and, with `--data-only`, PostgreSQL/Redis through the Compose
network; `bootstrap-host.sh --role single` opens the HTTPS port. Updated
`config/app.example.toml` (`public_base_url` to `https://api.jazebeh.ir:8443`),
`deploy/README.md` and `scripts/README.md`.

| Verification | Result |
|---|---|
| `bash -n` for every changed/new script and `sh -n` for the PostgreSQL init script | Passed. |
| `docker compose -f deploy/compose/production.yml config --quiet` with the required environment | Passed; the rendered network pins HAProxy at `172.28.0.2`, which the API trusts for forwarded headers. |
| PyYAML parse of `otel-collector-single.yaml`, `prometheus-single.yml`, `rules.yml` and `alertmanager.yml` | Passed. |
| `check-host-resources.sh --json` and `--warn-only` | Measured the local host; correctly failed below the 36-core budget and continued with `--warn-only`. |
| `preflight-deployment.sh --dry-run`, `single-host-release.sh --image IMG --dry-run`, `backup.sh --dry-run`, `restore-test.sh --dry-run`, `health-check.sh --compose --dry-run` | All completed with audit records and the documented command sequence. |
| PostgreSQL init script end-to-end in `postgres:16.4-alpine3.20` | Created `jazebeh_app`, set a SCRAM password containing a single quote, granted `CONNECT, CREATE`, and the role created a schema. |

Remaining external gates: exercising the unified file on the Ubuntu 24.04 host
(port 8443 preflight against `ss -ltn`, real certificate issuance/renewal,
HAProxy reload and TLS chain/expiry on 8443), the maintenance-window rollout and
rollback, the isolated restore drill with real backups/WAL, resource measurement
during the Phase 12 soak, and the live canary.
