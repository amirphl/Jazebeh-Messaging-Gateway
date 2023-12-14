# Deployment layout and commands

This folder is the deployment source of truth. No Kubernetes is used.

## Compose projects

- `compose/development.yml`: implemented local app roles + PostgreSQL + Kafka in KRaft mode + Redis + deterministic Candoo mock + OpenTelemetry Collector.

Production Compose projects (Phase 11):

- `compose/app-production.yml`: stateless API/worker blue-green slots for an application host.
- `compose/data-production.yml`: PostgreSQL + Kafka + Redis on server 4, plus pgBackRest for backups and WAL archiving and PostgreSQL/Redis Prometheus exporters.
- `compose/observability-production.yml`: Prometheus, Grafana, Alertmanager, OpenTelemetry Collector, node-exporter, Loki and Tempo on server 5. Sentry is deployed separately through `deploy-observability.sh --with-sentry`.

Supporting configuration lives under `deploy/observability/` (Prometheus, Alertmanager, Loki, Tempo), `deploy/otel-collector-production.yaml`, `deploy/haproxy.cfg` (rendered from the inventory) and `deploy/pgbackrest.conf`.

All images must be pinned by version and preferably digest. No production `latest` tags.

Production hosts run Ubuntu 24.04. Prefer a supported Alpine base for gateway runtime images and an official Alpine variant for each dependency that supports it. Build the gateway in a separate stage with a compatible musl toolchain and copy the executable and required runtime libraries into the final image. For services that require glibc or ship only a vendor-supported base, use their supported minimal image.

## Host roles

- `app-01` initially; later `app-02` and `app-03`.
- `data-04`: PostgreSQL, Kafka, Redis.
- `obs-05`: observability and Sentry.

Use `inventory/production.yaml` (copy from `inventory/production.example.yaml`) as the single source for app-node IPs, HAProxy backend ports, data/observability hosts, and approved administration/monitoring sources. Never commit secrets or production IPs if repository policy treats them as sensitive. The inventory is read by `scripts/lib/inventory.py`.

## Operator commands

```bash
# Prepare a new Ubuntu 24.04 host
sudo ./scripts/bootstrap-host.sh --role app --dry-run
sudo ./scripts/bootstrap-host.sh --role app

# Configure data and observability hosts
sudo ./scripts/deploy-data-server.sh --inventory inventory/production.yaml
sudo ./scripts/deploy-observability.sh --inventory inventory/production.yaml

# Add/remove application nodes
./scripts/register-app-node.sh app-02 --inventory inventory/production.yaml --dry-run
./scripts/register-app-node.sh app-02 --inventory inventory/production.yaml
./scripts/drain-app-node.sh app-02 --inventory inventory/production.yaml
./scripts/remove-app-node.sh app-02 --inventory inventory/production.yaml

# Release and rollback
./scripts/blue-green-deploy.sh --image ghcr.io/ORG/jazebeh-gateway:COMMIT_SHA \
    --node app-01 --inventory inventory/production.yaml
./scripts/rollback.sh --node app-01 --inventory inventory/production.yaml

# Schema, backup and recovery
./scripts/db-migrate.sh --target latest
./scripts/backup.sh --type full  # First backup, then schedule differential backups.
./scripts/restore-test.sh
```

The commands above define the required script interface; scripts must be implemented and tested before production use. They must be idempotent, use strict shell mode, support dry-run for changes, never accept secrets as command-line arguments and validate HAProxy/firewall configuration before reload.

The scripts read the inventory through `scripts/lib/inventory.py` (PyYAML, pinned in `requirements-dev.txt`) and manage HAProxy through `scripts/lib/haproxy.sh` plus the rendered `deploy/haproxy.cfg`. PostgreSQL archives each WAL segment directly to the pgBackRest repository. Run the initial full backup promptly after bringing up PostgreSQL. WAL files accumulate until the stanza and repository are ready. Mount durable storage at `JAZEBEH_BACKUP_DIR` and run the restore drill to verify WAL replay and database integrity. Data exporters are scraped by Prometheus on server 5; Kafka metrics require a JMX exporter sidecar and are not yet included.

## TLS and network

- Public DNS `api.jazebeh.ir` is managed through Parspack and points to HAProxy.
- Public ingress: TCP 443 only (plus port 80 only for redirect/ACME as configured).
- Data ports are not public. Server 4 firewall allows only registered app-node static IPs and approved monitoring/admin sources.
- Use TLS for PostgreSQL, Kafka SASL_SSL and Redis TLS/ACL even if private IP connectivity later becomes available.
- Server 5 allows OTLP/Sentry ingestion and Prometheus scrape from registered app nodes/data exporters only.

## Blue-green slots

Each app host runs `blue` and `green` slots on fixed local ports. HAProxy routes only to healthy active slots. Deploy the inactive slot, check `/health/live`, `/health/ready` and `/version`, run smoke tests, switch traffic, drain the previous slot and keep it available for rollback. DB migrations must be expand/contract and backward compatible with both app versions.

## Initial non-HA limitations

- Server 4 is one failure domain. Off-server pgBackRest backups/WAL archive are mandatory; non-zero RPO is accepted.
- HAProxy is initially one instance and may be colocated with app-01. It is a single point of failure until moved to a dedicated/managed load balancer or deployed redundantly.
- Server 5 at 4 CPU/8 GB RAM is below Sentry's official minimum. Upgrade before self-hosted Sentry production use.
