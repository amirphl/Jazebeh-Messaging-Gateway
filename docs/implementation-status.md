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

This phase has no database migrations or throughput benchmarks. The local repository has no hosted remote or PR link. Before Phase 1, run the three GitHub Actions jobs on the remote, require them in the protection rule for `main`, require review, and disable force pushes and branch deletion.


## Phase 1 — Local runtime foundation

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

The repository has one committed milestone (Phase 0) and no configured Git remote. The Phase 1 checks below cover the current working tree, which also includes preliminary later-phase code. Worker roles still run heartbeat loops. The later-phase code requires its own acceptance review.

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

This review added no migration. Existing working-tree migrations V001–V005 cover schemas, identity/finance, messaging/integration, reporting/archive and financial functions. No production benchmark was run. The next gate is a clean pinned Alpine build, full Compose smoke test and hosted CI/review. Subsequent phase records should document their own prerequisites, migrations and test evidence.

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

Remaining external gates are hosted GitHub Actions, required reviews, and `main` branch protection; this checkout has no hosted remote. Phase 4 prerequisites are the already-present wallet/ledger schema plus its own dedicated pricing, overflow, idempotency, reconciliation, and financial authorization review. Later-phase worker fixes listed above were necessary to keep the repository-wide verification suite green.
