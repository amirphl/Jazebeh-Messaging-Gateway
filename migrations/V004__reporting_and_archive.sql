CREATE TABLE reporting.daily_rollups (
    tenant_id uuid NOT NULL REFERENCES identity.tenants(id),
    day date NOT NULL,
    provider_id text NOT NULL,
    message_type text NOT NULL,
    sender_id text NOT NULL,
    status text NOT NULL,
    total_messages bigint NOT NULL DEFAULT 0 CHECK (total_messages >= 0),
    charged_toman bigint NOT NULL DEFAULT 0,
    refunded_toman bigint NOT NULL DEFAULT 0,
    refreshed_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY (tenant_id, day, provider_id, message_type, sender_id, status)
);

CREATE TABLE reporting.monthly_rollups (
    tenant_id uuid NOT NULL REFERENCES identity.tenants(id),
    month date NOT NULL CHECK (month = date_trunc('month', month)::date),
    provider_id text NOT NULL,
    message_type text NOT NULL,
    sender_id text NOT NULL,
    status text NOT NULL,
    total_messages bigint NOT NULL DEFAULT 0 CHECK (total_messages >= 0),
    charged_toman bigint NOT NULL DEFAULT 0,
    refunded_toman bigint NOT NULL DEFAULT 0,
    refreshed_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY (tenant_id, month, provider_id, message_type, sender_id, status)
);

CREATE TABLE archive.catalog (
    partition_name text PRIMARY KEY,
    range_start timestamptz NOT NULL,
    range_end timestamptz NOT NULL,
    target_uri text NOT NULL,
    checksum_sha256 text CHECK (checksum_sha256 ~ '^[0-9a-f]{64}$'),
    source_row_count bigint NOT NULL DEFAULT 0 CHECK (source_row_count >= 0),
    archive_row_count bigint NOT NULL DEFAULT 0 CHECK (archive_row_count >= 0),
    status text NOT NULL CHECK (status IN ('exporting', 'exported', 'verified', 'archived', 'pruned')),
    retention_approved_at timestamptz,
    retention_approved_by text,
    started_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    verified_at timestamptz,
    pruned_at timestamptz,
    last_error_code text,
    CHECK (range_end > range_start)
);

CREATE TABLE archive.messages (
    id uuid NOT NULL,
    tenant_id uuid NOT NULL,
    accepted_at timestamptz NOT NULL,
    client_message_id text NOT NULL,
    client_reference text,
    sender_id text NOT NULL,
    recipient text NOT NULL,
    body text,
    message_type text NOT NULL,
    status text NOT NULL,
    verification_state text NOT NULL,
    financial_state text NOT NULL,
    provider_id text NOT NULL,
    provider_message_id bigint,
    reserved_toman bigint NOT NULL,
    charged_toman bigint NOT NULL,
    refunded_toman bigint NOT NULL,
    delivered_at timestamptz,
    partition_name text NOT NULL REFERENCES archive.catalog(partition_name),
    PRIMARY KEY (id, accepted_at)
);

CREATE INDEX archive_messages_keyset ON archive.messages (tenant_id, accepted_at DESC, id DESC);
CREATE INDEX archive_messages_filter ON archive.messages (tenant_id, provider_id, message_type, sender_id, status, accepted_at DESC);

CREATE TABLE archive.provider_attempts (
    id uuid NOT NULL,
    message_id uuid NOT NULL,
    started_at timestamptz NOT NULL,
    finished_at timestamptz,
    attempt_number integer NOT NULL,
    outcome text NOT NULL,
    http_status integer,
    provider_code text,
    partition_name text NOT NULL REFERENCES archive.catalog(partition_name),
    PRIMARY KEY (id, started_at)
);

CREATE TABLE archive.status_observations (
    id uuid NOT NULL,
    message_id uuid NOT NULL,
    observed_at timestamptz NOT NULL,
    raw_status text NOT NULL,
    raw_code integer,
    normalized_status text NOT NULL,
    source text NOT NULL,
    partition_name text NOT NULL REFERENCES archive.catalog(partition_name),
    PRIMARY KEY (id, observed_at)
);

CREATE TABLE archive.inbound_messages (
    id uuid NOT NULL,
    tenant_id uuid NOT NULL,
    sender_id text NOT NULL,
    provider_id text NOT NULL,
    provider_message_id bigint NOT NULL,
    from_number text NOT NULL,
    body text NOT NULL,
    received_at timestamptz NOT NULL,
    partition_name text NOT NULL REFERENCES archive.catalog(partition_name),
    PRIMARY KEY (id, partition_name)
);

CREATE FUNCTION archive.guard_pruning() RETURNS trigger
LANGUAGE plpgsql AS $$
BEGIN
    IF NEW.status = 'pruned' THEN
        IF OLD.status <> 'archived' OR OLD.verified_at IS NULL OR OLD.checksum_sha256 IS NULL
           OR OLD.source_row_count <> OLD.archive_row_count
           OR OLD.retention_approved_at IS NULL OR OLD.retention_approved_by IS NULL THEN
            RAISE EXCEPTION 'archive partition is not verified and retention-approved';
        END IF;
    END IF;
    RETURN NEW;
END;
$$;

CREATE TRIGGER catalog_guard_pruning
BEFORE UPDATE ON archive.catalog
FOR EACH ROW EXECUTE FUNCTION archive.guard_pruning();
