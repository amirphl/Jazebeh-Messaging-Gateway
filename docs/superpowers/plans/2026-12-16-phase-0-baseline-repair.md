# Phase 0 Baseline Repair Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Restore a reproducible, warning-free Alpine CI build with passing tests and align the Phase 0 documentation with the requested repository policy.

**Architecture:** Keep the existing modular-monolith build and four-job CI structure. Correct dependency acquisition and CI service orchestration at their existing boundaries; use the existing CI and quality scripts as regression tests.

**Tech Stack:** C++23, CMake 3.29.3, Ninja 1.12.1, Conan 2.35.0, GCC 13.2.1, LLVM 18.1.6, Alpine 3.20.3, GitHub Actions, Docker Compose.

**Spec:** `docs/implementation-order.md`, Phase 0 and the definition of done; the user has explicitly limited repository policy to local version control and ordinary pull-request guidance.

## Global Constraints

- Use the committed `conan.lock` and pinned Alpine/GCC toolchain.
- Compile with `CMAKE_COMPILE_WARNING_AS_ERROR=ON` and require no production credentials.
- Build native Alpine packages for musl; Conan Center's Linux binaries may target glibc.
- Start the existing `kafka-init` service before tests that require the three Kafka topics.
- Remove branch-protection requirements from repository documentation.
- Keep changes limited to the confirmed Phase 0 baseline failures and any diagnostics exposed by the required checks.

## Review Focus

- A fresh Conan cache must not select prebuilt glibc libraries on Alpine; the clean Alpine build in Task 1 pins this.
- Kafka's container health does not imply required topics exist; the integration selection in Task 2 pins topic initialization.
- Pinned LLVM formatting must agree across developer machines and CI; Task 3 runs the repository wrapper with LLVM 18.
- Documentation must not retain contradictory repository-policy requirements; Task 4 searches all Markdown files for protection language.
- Generated build artifacts must stay out of the delivered change; Task 5 checks `git status` and the final diff.

---

### Task 1: Make Alpine dependency restoration musl-safe

**Files:**
- Modify: `.github/workflows/ci.yml`
- Modify: `README.md`
- Create: `scripts/prepare-linux-dependencies.sh`
- Modify: `deploy/runtime/Dockerfile.base`

**Interfaces:**
- Consumes: `conan install` with `conan/profiles/linux-gcc13` and `conan.lock`.
- Produces: Alpine CI dependency restoration with `--build='*'`; unchanged native glibc and macOS instructions retain their existing build policy.

- [ ] **Step 1: Establish the failing regression check**

Use the failed `build-and-test` job from GitHub Actions run `49595474983`; its link errors include `fstat64`, `__libc_single_threaded`, `setcontext`, and `fopen64` after Conan downloaded glibc-compatible packages on Alpine.

- [ ] **Step 2: Reproduce the clean Alpine failure locally**

Run the documented Conan/CMake build in `jazebeh-gateway-build-base:0.2.0-musl1` with an empty `CONAN_HOME` and a fresh clone. Confirm downloaded binary packages or the same undefined musl symbols. Use `HTTP_PROXY` and `HTTPS_PROXY` set to `http://127.0.0.1:12334` only if needed.

- [ ] **Step 3: Change Alpine restores to source builds**

In both Alpine CI jobs and the pinned Docker build instructions, replace `--build=missing` with `--build='*'`. Add `scripts/prepare-linux-dependencies.sh` to resolve the locked graph and replace the confirmed-dead `mirrors.edge.kernel.org` util-linux source URL with `www.kernel.org` without changing its locked SHA-256; invoke it from both Alpine CI jobs and the external base-image build. Leave the Ubuntu CodeQL dependency restore on its working glibc policy.

- [ ] **Step 4: Verify dependency restoration and the build**

Run the clean Alpine configure/build/test sequence with an empty Conan cache. Expected: locked recipes resolve, packages are built for Alpine, the gateway and tests link, and all non-dependency tests pass.

### Task 2: Initialize Kafka before integration tests

**Files:**
- Modify: `.github/workflows/ci.yml`

**Interfaces:**
- Consumes: the existing `kafka-init` Compose service in `deploy/compose/development.yml`.
- Produces: integration-test startup that waits for `postgres`, `kafka`, `kafka-init`, `redis`, `mock-candoo`, and `otel-collector`.

- [ ] **Step 1: Establish the failing regression check**

Use run `49595474983`: `api.acceptance` reports Kafka health as failing and `worker.lifecycle` cannot publish its inbox test events because the workflow omitted `kafka-init`.

- [ ] **Step 2: Add Kafka initialization to CI startup**

Add `kafka-init` to the existing `docker compose ... up --wait` service list so its successful completion gates the tests.

- [ ] **Step 3: Verify real dependency tests**

Start the same services and run `ctest --preset conan-release --output-on-failure -R '^(database[.](workflows|pool)|api[.]acceptance|worker[.]lifecycle|candoo[.]contract)$'`. Expected: all five selected tests pass.

### Task 3: Restore formatting and static-analysis gates

**Files:**
- Modify: `src/adapters/filesystem_archive.cpp`
- Modify: `scripts/check-static-analysis.sh` to use LLVM's parallel `run-clang-tidy` driver after the serial wrapper timed out at 7/46 files.
- Modify only if required by reproduced diagnostics: the exact reported C++ translation units.

**Interfaces:**
- Consumes: `scripts/check-format.sh` and `scripts/check-static-analysis.sh` with pinned LLVM 18.
- Produces: source compliant with the existing `.clang-format` and `.clang-tidy` policies.

- [ ] **Step 1: Verify the formatting failure**

Run `./scripts/check-format.sh` with LLVM 18. Expected before the fix: failure at `src/adapters/filesystem_archive.cpp:248`.

- [ ] **Step 2: Apply the pinned formatter**

Run pinned `clang-format` on the reported file and inspect the diff to ensure it contains formatting only.

- [ ] **Step 3: Run quality gates**

Run `./scripts/check-format.sh` and `./scripts/check-static-analysis.sh build/Release`. The static-analysis wrapper uses the same selected clang-tidy binary through `run-clang-tidy -j 4` by default, with `JAZEBEH_STATIC_ANALYSIS_JOBS` available to override parallelism. Expected: both exit zero. Investigate and minimally correct any additional diagnostics before rerunning the affected checks.

### Task 4: Align repository policy and Phase 0 records

**Files:**
- Modify: `docs/implementation-order.md`
- Modify: `docs/implementation-status.md`
- Modify: `README.md`
- Modify: `docs/superpowers/plans/2026-12-16-phase-0-baseline-repair.md` if its policy wording needs clarification.

**Interfaces:**
- Consumes: the user's instruction to remove hosted repository-setting requirements from documents.
- Produces: local version-control and ordinary pull-request guidance without hosted branch-setting requirements.

- [ ] **Step 1: Locate every requirement**

Search all tracked documentation and workflows for hosted branch-setting terminology. Remove those requirements rather than documenting them as pending; retain ordinary pull-request review guidance unrelated to repository settings.

- [ ] **Step 2: Update Phase 0 implementation status**

Record the repaired Alpine dependency policy, Kafka initialization, exact local verification results, hosted run result if available, no migrations, and no benchmark. Update historical records to reflect the configured remote and existing hosted runs.

- [ ] **Step 3: Verify documentation consistency**

Search for the removed terminology again and inspect the Phase 0 sections. Expected: no hosted branch-setting requirement remains and build commands match CI.

### Task 5: Verify the delivered checkout

**Files:**
- Modify: `docs/implementation-status.md` with final exact command results.
- Modify: `scripts/check-dependencies.sh` to reject unresolved graph nodes exposed by verification.
- Modify: `src/entrypoints/main.cpp`, `src/adapters/postgresql.hpp`, and `src/adapters/postgresql.cpp` to make worker lease release honor the remaining shutdown budget exposed by repeated `process.roles` failures.
- Modify: `scripts/dev/up.sh` to support empty `--no-build` options on the host's Bash 3.2, as exposed by the packaged smoke test.

**Interfaces:**
- Consumes: all preceding repairs.
- Produces: a verified working tree with only intentional source, CI, plan, and documentation changes.

- [ ] **Step 1: Repair dependency-graph validation exposed by verification**

The host run returned zero while its JSON graph contained `binary: "Missing"` nodes. Parse `build/dependency-graph.json` after `conan graph info` and exit nonzero for graph errors, invalid nodes, or missing binaries before running `pip-audit`. Verify the same script fails on the host's unrestored Linux graph and passes in the restored Alpine cache.

- [ ] **Step 2: Bound worker shutdown by its remaining deadline**

Repeated `process.roles` failures show a five-second worker query followed by a five-second lease-release query. Start the close context before joining the worker and apply its remaining milliseconds to the database client before `WorkerService::close`. Verify the refund-worker-only reproduction, then the complete `process.roles` test.

- [ ] **Step 3: Run the complete local Phase 0 gate**

Run the pinned Alpine configure/build, full `ctest --preset conan-release --output-on-failure`, `./build/Release/jazebeh-gateway --version`, both quality scripts, and `./scripts/check-dependencies.sh`. Expected: every command exits zero and the version is `jazebeh-gateway 0.2.0`.

- [ ] **Step 4: Run the real dependency and packaged-runtime checks**

Run the five integration tests and the Compose smoke test covered by CI. If `--no-build` fails on Bash 3.2's empty-array expansion, use explicit command branches and rerun. Expected: all selected tests and all seven role smoke checks pass.

- [ ] **Step 5: Inspect the final change**

Run `git status --short` and `git diff --check`, then review the complete diff. Remove only artifacts created by this repair that are not part of the requested delivery and report any externally blocked check explicitly.
