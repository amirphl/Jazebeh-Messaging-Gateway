# Required operational scripts

Scripts are part of the production deliverable, not ad-hoc shell snippets. Every script must:

- use `#!/usr/bin/env bash` and `set -euo pipefail`;
- validate required commands, arguments and environment before changing anything;
- support `--dry-run` for infrastructure or destructive changes;
- never print secrets or accept passwords/API keys as command-line arguments;
- use root only for host/firewall/Docker operations that require it;
- write an audit log with operator, host, command, timestamp and result;
- be safe to run twice (idempotent) or explicitly reject a repeated operation;
- fail non-zero and roll back partial configuration if validation fails.

## Existing script inventory

The descriptions below cover the earlier split-host implementation. Its inventory,
firewall, node registration and blue-green release commands target that topology.
For the planned single-server release, use the [Phase 11 procedure](../deploy/README.md).
Bootstrap, migration, backup, isolated restore and health scripts need verification
against the unified project before operators can rely on them.

| Script | Required behavior |
|---|---|
| `bootstrap-host.sh` | Verify Ubuntu 24.04, install Docker Engine and Compose plugin from official repositories, configure service user, directories, time sync, firewall baseline and log rotation. |
| `deploy-data-server.sh` | Deploy PostgreSQL/Kafka/Redis Compose stack, TLS/SASL/ACLs, persistent volumes, exporters, health checks and backup/WAL archiving. |
| `deploy-observability.sh` | Deploy Prometheus/Grafana/Alertmanager/OTel stack and official Sentry self-hosted stack in isolated networks/volumes. Check server-5 memory before starting Sentry. |
| `register-app-node.sh` | Add app node to inventory, provision unique credentials/certs, update server-4/server-5 allowlists and HAProxy, validate and reload. |
| `drain-app-node.sh` | Remove node from new traffic, wait for in-flight HTTP requests, stop claiming Kafka jobs, finish/release leases and mark node drained. |
| `remove-app-node.sh` | Remove drained node from HAProxy/inventory/firewalls and revoke its service credentials/certificates. |
| `blue-green-deploy.sh` | Pull immutable image, run compatibility checks, start inactive slot, health/smoke test, switch HAProxy, drain old slot and preserve rollback image. |
| `rollback.sh` | Switch to prior slot/image, restore previous worker activation and verify. Never attempt unsafe destructive DB rollback. |
| `db-migrate.sh` | Acquire one migration lock, verify current schema version, run ordered migration, record checksum and verify compatibility. |
| `backup.sh` | Run pgBackRest backup, verify repository/WAL freshness, alert on failure and print non-secret status. |
| `restore-test.sh` | Restore to isolated temporary database, run table/partition/ledger/message integrity checks and clean up only after success. |
| `health-check.sh` | Verify app endpoints, DB/Kafka/Redis TLS connectivity, provider sandbox (optional), telemetry ingestion and backup freshness. |

## Single-server scripts

The unified `deploy/compose/production.yml` replaces the split-host layout for
Phase 11. These scripts operate on that file and the one-host topology:

| Script | Required behavior |
|---|---|
| `check-host-resources.sh` | Measure host RAM, CPU cores and SSD free space against the 12 GB / 36 cores / 100 GB budget. `--json` for automation, `--warn-only` to continue below budget. |
| `preflight-deployment.sh` | Pre-deploy: resources, free HTTPS port, required secrets, Compose and pinned HAProxy configuration. `--verify-tls URL` checks the served certificate chain/expiry and probes `/health/ready` on 8443. |
| `single-host-release.sh` | Maintenance-window release: preflight, backup freshness, pause ingress, drain roles, record pending/ambiguous submissions, apply the migration once, start the pinned release, verify each role and smoke-test the TLS edge. `--rollback IMAGE` restores a previous image. |

`backup.sh`, `restore-test.sh` and `health-check.sh --compose` target the unified
project. `health-check.sh --compose` verifies the seven roles and (with
`--data-only`) PostgreSQL/Redis through the Compose network without published
ports.

## Local development shortcuts

The developer experience should provide:

```bash
./scripts/dev/up.sh
./scripts/dev/test.sh
./scripts/dev/down.sh

# Native gateway development: dependencies only
./scripts/dev/up-dependencies.sh
python3 scripts/dev/smoke.py

# Native macOS Conan packages, after creating the macos-jazebeh profile
./scripts/dev/install-macos-dependencies.sh

# Migration command arrives with the Phase 2 database foundation.
```

`up.sh` starts the app dependencies and deterministic mock Candoo. It must not require production credentials. Live Candoo sandbox tests are opt-in and separately configured.
