# Single-server production deployment

Phase 11 targets one Ubuntu 24.04 server with 12 GB available RAM, 36 CPU cores and 100 GB available SSD. The unified production Compose file is [`compose/production.yml`](compose/production.yml). It must pass the acceptance checks below on the production-shaped host before live traffic.

## Services and access

Use one production Compose file for HAProxy, the API, outbox relay, submit, status, inbound sync and refund workers, the admin role, PostgreSQL, one KRaft Kafka broker, Redis, pgBackRest, OpenTelemetry Collector, Prometheus, Alertmanager, Grafana and exporters. Run one instance per role. Pin images, mount secrets as files, persist data in volumes and resolve dependencies by Compose service name. Retain PostgreSQL SCRAM/TLS, Kafka SASL/TLS and ACLs, and Redis TLS/ACLs. Provision the three gateway topics before workers start.

Publish only HAProxy HTTPS on configurable TCP 8443. Check host listeners with `ss -ltn` before deployment, confirm the port is free, and allow it through the firewall. Do not publish the former split-host 80/443 endpoints on this topology. Use `https://api.jazebeh.ir:8443` for client traffic and keep data, health, dashboard and scrape ports internal. Use a DNS-01 challenge for certificate issuance and renewal. Mount the renewed certificate and key, validate the HAProxy configuration, reload, and check the served chain and expiry on 8443.

## Provisional resource budget

These are planning allowances for the available capacity. Measure actual usage at startup, during the Phase 12 soak and during backup before setting production limits.

| RAM allowance | GB | Local SSD allowance | GB |
|---|---:|---|---:|
| PostgreSQL and backup process | 3 | PostgreSQL data and WAL | 40 |
| Kafka and Redis combined | 2 | Kafka segments and Redis persistence | 15 |
| Gateway roles and HAProxy | 2 | Images, container layers and rollback image | 12 |
| Monitoring and exporters | 2 | Metrics and rotated local logs | 8 |
| Host, cache and maintenance headroom | 3 | Free space for growth and maintenance | 25 |
| **Total** | **12** | **Total** | **100** |

Share the 36 cores across the stack and measure CPU contention under concurrent work. Bound Kafka and Prometheus retention, rotate container logs and alert before consuming the free-space reserve. Keep the backup repository and verified archive export off-host. Defer Loki, Tempo and self-hosted Sentry until a later resource review.

## Maintenance-window release and recovery

1. Retain the previous pinned image and configuration. Verify backup freshness, WAL archival and migration compatibility. Confirm enough disk for the new image and migration.
2. Pause customer ingress, let in-flight requests finish, stop workers claiming jobs and drain or release leases. Record pending and ambiguous provider submissions.
3. Apply the migration once, verify schema status and start the pinned release. Check internal liveness, readiness and version for each running role. Smoke-test through the TLS edge with customer ingress restricted. Reopen gradually after the checks pass.
4. If checks fail, keep ingress paused. Restore the previous image and configuration only if compatible with the current schema. Otherwise keep writers stopped and recover to a verified database from off-host backup and WAL. Reconcile writes and provider activity after the recovery point, including wallet and ledger entries, before resuming.

A host failure takes the whole gateway offline. Schedule pgBackRest backups and continuous WAL archiving, alert on freshness, and verify archive files independently. Rehearse restoring onto isolated storage without live provider access. Record the latest recovered transaction time, potential loss window and elapsed time to resume service. Agree on acceptable recovery objectives before launch.

## Existing repository assets

`compose/production.yml` is the single-host target with HAProxy on 8443, one
instance per gateway role, PostgreSQL with pgBackRest, one KRaft broker, Redis,
exporters and lean monitoring. Its supporting files are `haproxy-single.cfg`,
`otel-collector-single.yaml`, `observability/prometheus-single.yml` and the
`postgres-init/` role bootstrap. `scripts/preflight-deployment.sh`,
`scripts/check-host-resources.sh` and `scripts/single-host-release.sh` operate
on it, and `backup.sh`, `restore-test.sh` and `health-check.sh --compose` verify
against it.

`compose/development.yml` runs the local development environment. The existing `compose/app-production.yml`, `compose/data-production.yml` and `compose/observability-production.yml` implement the earlier split-host design with blue-green application slots. The inventory, HAProxy template and topology-specific scripts also target that layout. Their historical validation does not establish single-host readiness. See the [script inventory](../scripts/README.md) and [phase roadmap](../docs/implementation-order.md).
