# Jazebeh Messaging Gateway

Jazebeh is a C++23 multi-tenant messaging gateway. The approved v1 architecture uses a modular monolith with separately runnable API and worker roles, PostgreSQL as the source of truth, Kafka for durable work notifications, and Redis for distributed rate limiting and short-lived caching.

**Current status:** Phases 1–10 have local implementation records. The gateway includes runtime/health foundations, migrations, tenant identity and admin operations, financial core, scoped customer APIs, distributed rate limiting, durable acceptance, provider submission, delivery-status reconciliation, settlement/refunds, tenant-isolated inbound SMS, hot/archived reporting, and verified archive pruning. Authenticated Candoo sandbox verification and production launch gates remain separate.

The production target is one Ubuntu server with 12 GB available RAM, 36 CPU cores and 100 GB available SSD. The unified [Phase 11 Compose file](deploy/compose/production.yml) serves the gateway at `https://api.jazebeh.ir:8443`. Single-host capacity certification and live launch gates remain external. See the [deployment guide](deploy/README.md) and [launch runbook](docs/production-launch.md).

## Documents

- [Implementation order](docs/implementation-order.md)
- [Implementation status](docs/implementation-status.md)
- [Public OpenAPI contract](openapi/openapi-v1.yaml)
- [Non-secret example configuration](config/app.example.toml)
- [Deployment requirements](deploy/README.md)
- [Operational script requirements](scripts/README.md)

## Pinned toolchain

| Component | Version |
|---|---|
| Build and CI image | Alpine 3.20.3, digest `sha256:1e42bbe2508154c9126d48c2b8a75420c3544343bf86fd041fb7527e017a4b4a` |
| Compiler | GCC 13.2.1 |
| Language | C++23, without compiler extensions |
| CMake | 3.29.3 |
| Ninja | 1.12.1 |
| Conan | 2.35.0 |
| GoogleTest | 1.17.0, resolved through `conan.lock` |
| Runtime libraries | Drogon 1.9.14, toml++ 3.4.0, spdlog 1.17.0, OpenTelemetry 1.22.0, libpq 16.15, librdkafka 2.11.1, redis-plus-plus 1.3.15 |
| Formatting/static analysis | LLVM 18.1.6 |

Ubuntu 24.04 is a supported server host OS, not a requirement for build or application containers. No service credentials are needed to build or test.

## Build with Docker

Build the pinned development image:

```bash
docker build --file deploy/ci/Dockerfile --tag jazebeh-ci:phase0 .
```

Start an isolated build shell with the repository mounted and an unprivileged user:

```bash
docker run --rm -it \
  --user "$(id -u):$(id -g)" \
  --env HOME=/tmp/jazebeh-home \
  --volume "$PWD:/workspace" \
  jazebeh-ci:phase0
```

Inside the container, resolve dependencies exclusively from the committed lockfile, then configure, build and test:

```bash
./scripts/prepare-linux-dependencies.sh
conan install . \
  --profile:all=conan/profiles/linux-gcc13 \
  --lockfile=conan.lock \
  --build='*'
cmake --preset conan-release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build --preset conan-release --parallel
ctest --preset conan-release --output-on-failure
./build/Release/jazebeh-gateway --version
```

The final command prints

```text
jazebeh-gateway 0.2.0
```

Conan creates `build/Release` and a local `CMakeUserPresets.json`; both are ignored by Git.

## Native build on Arch Linux

On x86_64 Arch with GCC 16, use the local Conan profile. The example assumes CMake, Ninja and the repository's Python virtual environment are available. Use a separate checkout for native and container builds because the generated presets contain absolute paths.

```bash
source .venv/bin/activate
conan install . --profile:all=conan/profiles/local-gcc16 --lockfile=conan.lock --build=missing
cmake --preset conan-release -DCMAKE_COMPILE_WARNING_AS_ERROR=ON
cmake --build --preset conan-release
ctest --preset conan-release --output-on-failure
```

For a fresh checkout, create the environment with `python -m venv .venv` and install the pinned Python tools with `.venv/bin/pip install -r requirements-dev.txt`. Conan supplies GoogleTest. Use the Alpine toolchain above to reproduce the CI compiler and LLVM checks.

## Native dependencies on macOS

Use a separate checkout from container builds because Conan's generated presets
contain absolute paths. Install the pinned tools and create a local profile:

```bash
python3 -m venv .venv
.venv/bin/python -m pip install -r requirements-dev.txt
source .venv/bin/activate
conan profile detect --name macos-jazebeh
```

If your network requires a proxy, configure it before installing dependencies.
For example, replace the address below with your running proxy's address:

```bash
export HTTP_PROXY=http://127.0.0.1:12334
export HTTPS_PROXY=http://127.0.0.1:12334
```

Then install the dependencies:

```bash
./scripts/dev/install-macos-dependencies.sh
```

The script runs the following Conan command with C++23 and the committed
lockfile, building missing packages from source:

```bash
conan install . \
  --profile:all=macos-jazebeh \
  --settings:all=compiler.cppstd=23 \
  --lockfile=conan.lock \
  --build=missing
```

It warns if no
HTTPS or all-protocol proxy is configured, but still attempts a direct
connection. If Conan Center returns 403, check that your proxy is running and
accessible; a proxy is not necessary on every network. The script does not
check proxy connectivity. Dependency installation and the native gateway build
have been verified on Intel macOS.

## Quality and security checks

Run these commands in the development container after Conan install and CMake configure:

```bash
./scripts/check-format.sh
./scripts/check-static-analysis.sh build/Release
./scripts/check-dependencies.sh
```

The dependency check validates the restored Conan graph offline, rejects missing or invalid packages, and audits the Python build-tool dependency set with `pip-audit`, without requiring an access token. Static analysis uses LLVM's parallel driver with four jobs by default; set `JAZEBEH_STATIC_ANALYSIS_JOBS` to adjust local resource usage. GitHub Actions also compiles warnings as errors, runs unit and CLI tests, and runs CodeQL on Ubuntu 24.04. Build, test, formatting and clang-tidy use the pinned Alpine environment.

## Local runtime

### Build with an offline base image

**Do not build the base image on the local device.** The developer provides
`jazebeh-gateway-build-base:0.2.0-musl1` externally as an image archive. Load the
provided archive on the Mac, then build the gateway:

```bash
docker image load -i jazebeh-gateway-build-base-0.2.0-musl1.tar.gz
docker compose -f deploy/compose/development.yml build api
```

The base image includes the pinned build tools, Conan dependency cache, and
runtime packages. The gateway build resolves Conan dependencies without network
access. Obtain an updated base image from the developer whenever `conanfile.py`,
`conan.lock`, the Linux Conan profile, `requirements-dev.txt`, or the base
Dockerfile changes. The base Dockerfile is for external image preparation only.
The Compose service images are separate and must also be present locally.

After the gateway image has been built, start the services and verify all roles
and the sample request:

```bash
./scripts/dev/up.sh --no-build
python3 scripts/dev/smoke.py
```

This starts PostgreSQL, single-broker Kafka in KRaft mode, Redis, the
deterministic Candoo mock, the OpenTelemetry Collector, and all application
roles. The smoke test checks liveness, readiness, versions, and a sample trace.
`--no-build` omits Compose's `--build` option so an existing gateway image can
be reused; Compose may still build a missing image. Service images missing from
the local Docker cache may be pulled from their registries.

Alternatively, start the stack and explicitly build the gateway image first:

```bash
./scripts/dev/up.sh
```

No production credentials are required. Development-only trust/no-auth listeners are confined to the local Compose environment; production configuration rejects them. Verify every role and the sample request:

```bash
python3 scripts/dev/smoke.py
./scripts/dev/down.sh
```

`./scripts/dev/reset.sh --dry-run` shows the destructive local-volume reset without running it.

The API listens on `127.0.0.1:8080`. Outbox relay, submit worker, status worker, inbound sync worker, refund worker, and admin health listeners use ports 8081 through 8086 respectively. Every role supports `/health/live`, `/health/ready`, and `/version`. Readiness checks PostgreSQL, Kafka, and Redis; liveness does not depend on them. `GET /internal/runtime/sample` demonstrates explicit controller → application → dependency context propagation and returns a trace ID.

For production, provision the three Kafka topics before starting application roles. Run `scripts/provision-kafka-topics.sh <bootstrap-server> <client-properties-file>` with Kafka's `kafka-topics.sh` on `PATH` and a protected client properties file containing the broker's SASL/TLS admin settings. The command creates missing topics with 12 partitions and one replica; it does not change existing topics. Kafka readiness requires all three topics to have partitions.

The relay retries failed Kafka publications and retains them in the unpublished metrics. Outbox rows dead-lettered by older releases remain excluded from automatic delivery: inspect `integration.dead_letters` and reconcile any previous publication before an operator clears `dead_lettered_at` and its lease for a safe retry. An acknowledgement lost before marking can cause a duplicate. Ordering is maintained within an event type when prior records are visible to the relay; Kafka does not order separate topics or guarantee order around an acknowledgement timeout followed by a retry. Consumers must deduplicate by event ID. Malformed-event dead letters retain the Kafka topic, partition, and offset without retaining the payload; Kafka retention limits how long the source remains available.

View structured request logs and exported telemetry:

```bash
curl -H 'X-Request-Id: local-sample' http://127.0.0.1:8080/internal/runtime/sample
docker compose -f deploy/compose/development.yml logs api
docker compose -f deploy/compose/development.yml logs otel-collector
```

For a native gateway process, start only the dependencies with `./scripts/dev/up-dependencies.sh`, then override their addresses:

```bash
export JAZEBEH__DATABASE__HOST=127.0.0.1
export JAZEBEH__DATABASE__PORT=15432
export JAZEBEH__KAFKA__BROKERS=127.0.0.1:19094
export JAZEBEH__REDIS__HOST=127.0.0.1
export JAZEBEH__REDIS__PORT=16379
export JAZEBEH__OBSERVABILITY__OTLP_ENDPOINT=http://127.0.0.1:4318
./build/Release/jazebeh-gateway --role api --config config/app.development.toml
```

## Customer API contract

The canonical contract is `openapi/openapi-v1.yaml`. The API serves that exact file at `/openapi-v1.yaml` and Swagger UI at `/docs`. Validate it, test route/scope parity and compatibility detection, and generate a matching Swagger artifact with:

```bash
python3 scripts/check-openapi.py validate openapi/openapi-v1.yaml
python3 tests/contract/openapi_workflow.py
python3 scripts/check-openapi.py swagger openapi/openapi-v1.yaml build/swagger-ui
```

Message creation requires `Idempotency-Key`; authentication uses `X-API-Key`. Protected routes enforce per-key and per-IP Redis limits and return `X-RateLimit-Limit`, `X-RateLimit-Remaining`, and `Retry-After` where applicable. Forwarded client IPs are trusted only from `http.trusted_proxies`. Redis failures reject protected requests with 503 when `rate_limit.fail_closed=true`.

## Candoo provider contract

The deterministic mock contract suite runs with dependency integration tests and covers active and archived status lookups by both correlation ID types. Archived customer IDs use `/api/v3.0.1/get-status-archive-customer-id/YYYY-MM-DD`; archived provider message IDs use `/api/v3.0.1/get-status-archive/YYYY-MM-DD`. Dates are the provider-local submission dates after the 48-hour active window.

To execute valid-send, active-status, and invalid-credential sandbox checks explicitly, provide verified contractual limits and a test recipient; the API key is read from a file and is never a command-line argument. Submission batches contain at most 100 messages and flush on the positive `candoo.batch_flush_ms` cadence using independent reusable HTTP connections.

```bash
python3 tests/contract/candoo_contract.py build/Release/jazebeh-candoo-contract-test \
  deploy/mock-candoo/server.py --sandbox --base-url https://sandbox.example \
  --api-key-file /run/secrets/candoo-api-key --sender 982100000000 \
  --recipient 989120000000 --messages-per-second VERIFIED_MPS \
  --requests-per-second VERIFIED_RPS
```

The sandbox command performs real provider requests. Add `--verify-batch-100` to include a real 100-message batch, which may incur provider charges. Deterministic mock tests cover the 100-item ceiling, rejected items, insufficient credit, rate limiting, timeouts, response loss, and malformed responses; these fault scenarios are not forced against a real account. Development configuration keeps Candoo disabled until its secret and contractual messages/second limit are configured. Authenticated archive verification additionally requires known IDs from a message older than 48 hours. Add all three archive arguments to run both archived lookups:

```bash
  --archive-date YYYY-MM-DD --archive-customer-id CUSTOMER_ID \
  --archive-message-id MESSAGE_ID
```

The archive date is the provider-local submission date. These values and the API key stay outside source control. Route probes and mock responses do not replace that sandbox check.

`candoo.verification_minutes` controls the 15–120 minute delivery verification window and defaults to 60. `candoo.status_poll_interval_seconds` independently controls active and terminal-status polling; terminal polling detects late corrections, which append observations and move the message to finance review without mutating ledger history. Unresolved and contradictory statuses retain their reservation.

The refund worker applies `finance.refund_schedule` in `finance.refund_timezone`. `finance.refund_min_age_hours` defaults to 72 and is measured from the first verified terminal observation, falling back to the previous status timestamp or acceptance time for older records. Later observations do not restart the eligibility window. Claims contain at most 100 messages from one tenant, and each batch commits its journals, wallet projection, allocation links, and message financial states together. The same worker performs and records a daily wallet/ledger/message reconciliation. `GET /v1/inbound-messages` supports `from`, `to`, `sender_id`, `from_number`, `limit`, and cursor paging for the authenticated tenant only.

## Reporting and archive

`GET /v1/reports/messages` uses keyset pages and supports date range, provider, message type, sender, normalized status, client reference/campaign ID, and explicit `include_body=true`. Bodies are null by default. `GET /v1/reports/summary` supports `day`, `week`, `month`, and `total` custom-range aggregation. Charge and refund amounts come from immutable settlement/refund journals. Hot and verified archived rows use the same response schema, and current-month hot rows are visible without waiting for rollup refreshes. Daily/monthly rollups are refreshed by the daily worker and by the `reporting-refresh` admin command.

The initial archive target is a JSONL file per monthly partition under `retention.archive_root`, which must be an off-server mount in production. Export uses a consistent read snapshot and 1,000-row keyset batches. Verification loads invisible batches, compares per-table counts, and runs representative message and summary queries before marking the catalog `archived`; only `archived` and `pruned` entries are exposed by report queries. Each job is lease-fenced and safe to rerun after interruption. Filesystem checksums are checked during export, verification, and pruning.

Run archive jobs through the admin role with an input file containing `{"partition_name":"messages_YYYY_MM"}`:

```bash
./build/Release/jazebeh-gateway --role admin --command archive-export \
  --config config/app.development.toml --operator NAME --reason TEXT --input INPUT.json
./build/Release/jazebeh-gateway --role admin --command archive-verify \
  --config config/app.development.toml --operator NAME --reason TEXT --input INPUT.json
./build/Release/jazebeh-gateway --role admin --command archive-list \
  --config config/app.development.toml --operator NAME --reason TEXT --input INPUT.json
```

Use `{"partition_name":"messages_YYYY_MM","dry_run":true}` with `archive-prune` to inspect eligibility. Actual pruning requires `"approve":true`, verified archive data, and the configured retention window. Pruning rechecks the archive file, loaded counts, representative queries, and hot counts before dropping provider partitions first and message partitions second in one transaction. Ledger journals, message registry entries, audit records, and the JSONL archive are retained. Archive read failures surface as service errors.

## Configuration

`config/app.development.toml` is the local non-secret configuration. `config/app.example.toml` documents production settings. Environment overrides use `JAZEBEH__SECTION__KEY`, for example `JAZEBEH__HTTP__PORT=9080` and `JAZEBEH__DATABASE__HOST=127.0.0.1`. CLI role/config arguments take precedence over their environment equivalents; environment scalar values override the TOML file. Unknown keys, type errors, invalid URLs/limits/pools, missing required secret files, and unsafe production settings stop startup.

Validate and print redacted diagnostics without opening dependency clients:

```bash
./build/Release/jazebeh-gateway --role admin --check-config --config config/app.development.toml
```

Secrets are accepted only through files. Diagnostics report `*_configured` booleans, never secret values. Logs redact credentials, message bodies, and full recipient numbers. OTLP traces and metrics use `observability.otlp_endpoint`; set `JAZEBEH__OBSERVABILITY__ENABLED=false` to disable exporters in isolated tests.

## Repository policy

Development occurs on short-lived branches and pull requests into `main`. Review each increment against its acceptance criteria and verification record before merging.

Do not commit credentials, production secrets, generated build output, or floating production image tags. Review each increment against the acceptance criteria and verification record before advancing to the next phase.
