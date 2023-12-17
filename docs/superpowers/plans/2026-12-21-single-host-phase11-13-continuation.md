# Single-Host Phase 11-13 Continuation Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Finish and verify the single-host Phase 11-13 implementation without implementing any Phase 14 extension.

**Architecture:** Keep the existing C++ modular monolith and PostgreSQL/Kafka/Redis architecture unchanged. Add one unified Docker Compose production topology, one-host operational scripts, exact 8443 contract consistency, and a contract test that protects the new deployment surface.

**Tech Stack:** C++23, CMake/CTest, Python 3 contract scripts, Bash, Docker Compose, HAProxy, PostgreSQL/pgBackRest, Kafka KRaft, Redis, OpenTelemetry.

**Spec:** `docs/implementation-order.md`, especially Phase 11, Phase 12, and Phase 13; and `docs/implementation-status.md`.

## Global Constraints

- Excluding Phase 14; do not add providers, webhooks, WebSocket, messenger, mixed-channel, or suppression features.
- PostgreSQL remains authoritative; no new provider calls or Kafka waits inside business transactions.
- Production public API is `https://api.jazebeh.ir:8443/v1`.
- One host publishes only HAProxy HTTPS on configurable TCP 8443.
- Real Candoo limits, credentials, pricing, and sandbox behavior remain external gates.
- Preserve existing staged/unstaged user changes and do not revert unrelated work.

## Review Focus

- Release script must invoke the real admin CLI argument names; test migration/status commands through a static contract.
- Public contract and runtime/example configuration must agree on 8443.
- The unified Compose file must publish no 80/443 port accidentally.
- Stale "pending implementation" and "planned Compose" language must not contradict the implemented file.
- Proxy support must not leak secrets or alter provider retry/ambiguity semantics.

---

### Task 1: Add failing single-host contract test

**Files:**
- Create: `tests/contract/single_host_workflow.py`
- Modify: `CMakeLists.txt`

**Interfaces:**
- Consumes: repository paths for Compose, OpenAPI, example config, release script, implementation docs.
- Produces: CTest name `single_host.workflow` and assertion failures for contract drift.

- [ ] **Step 1: Write the contract test**

Create `tests/contract/single_host_workflow.py` that asserts:
1. `deploy/compose/production.yml` contains exactly a host mapping for 8443 and no host mapping for 80 or 443.
2. `deploy/haproxy-single.cfg` binds 8443.
3. `openapi/openapi-v1.yaml` serves `https://api.jazebeh.ir:8443/v1`.
4. `config/app.example.toml` has `public_base_url = "https://api.jazebeh.ir:8443"`.
5. `scripts/single-host-release.sh` contains `--role admin --command migrate` and `--role admin --command migration-status`, never bare `admin --role`.
6. `docs/implementation-order.md` no longer says the production file is pending implementation.
7. `README.md` no longer describes the production Compose file as planned.

- [ ] **Step 2: Register CTest**

Add `single_host.workflow` to `CMakeLists.txt` with `COMMAND ${Python3_EXECUTABLE} tests/contract/single_host_workflow.py`.

- [ ] **Step 3: Run RED**

Run: `ctest --preset conan-release --output-on-failure -R '^single_host[.]workflow$'`

Expected: FAIL on at least one of the 8443/OpenAPI/release-script/documentation assertions.

### Task 2: Fix release and public contract inconsistencies

**Files:**
- Modify: `scripts/single-host-release.sh`
- Modify: `openapi/openapi-v1.yaml`
- Modify: `config/app.example.toml`

- [ ] **Step 1: Fix admin CLI invocation**

Change both release-script migration commands to:
`--role admin --command migrate --config /etc/jazebeh/app.toml` and
`--role admin --command migration-status --config /etc/jazebeh/app.toml`.

- [ ] **Step 2: Align public API URL**

Set the OpenAPI server URL to `https://api.jazebeh.ir:8443/v1`.

- [ ] **Step 3: Run contract test**

Run: `ctest --preset conan-release --output-on-failure -R '^single_host[.]workflow$'`

Expected: PASS for URL and release-script assertions.

### Task 3: Remove stale implementation and deployment wording

**Files:**
- Modify: `README.md`
- Modify: `docs/implementation-order.md`
- Modify: `deploy/README.md`

- [ ] **Step 1: Update README status**

Describe `deploy/compose/production.yml` as implemented and only Phase 12 hardware certification/live launch as external gates.

- [ ] **Step 2: Update implementation-order status**

Replace the pending-production-file sentence with a reference to `deploy/compose/production.yml` and preserve external Phase 11 gates.

- [ ] **Step 3: Confirm deploy guide**

Keep the guide as a one-host guide and remove split-host-only wording that contradicts the unified target.

- [ ] **Step 4: Run contract test**

Run: `ctest --preset conan-release --output-on-failure -R '^single_host[.]workflow$'`

Expected: PASS.

### Task 4: Validate scripts, Compose, OpenAPI, build, and tests

**Files:**
- Validate existing files; no production code changes unless the checks expose a defect.

- [ ] **Step 1: Syntax-check shell scripts**

Run: `for f in $(find scripts -name '*.sh' | sort); do bash -n "$f" || exit 1; done`

Expected: exit 0.

- [ ] **Step 2: Validate Compose files**

Run production, development, and split-host Compose validation with only required local dummy variables.

Expected: every config command exits 0.

- [ ] **Step 3: Validate OpenAPI and contract workflow**

Run: `python3 scripts/check-openapi.py validate openapi/openapi-v1.yaml` and `python3 tests/contract/openapi_workflow.py`.

Expected: valid contract and workflow pass.

- [ ] **Step 4: Run build and full test suite**

Run: `cmake --build --preset conan-release --parallel 6` and `ctest --preset conan-release --output-on-failure`.

Expected: build exit 0 and 48/48 tests pass.
