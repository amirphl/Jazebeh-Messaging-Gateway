CREATE SEQUENCE messaging.provider_correlation_seq;

CREATE TABLE messaging.message_registry (
    id uuid PRIMARY KEY,
    tenant_id uuid NOT NULL REFERENCES identity.tenants(id),
    client_message_id text NOT NULL CHECK (length(client_message_id) BETWEEN 1 AND 128),
    accepted_at timestamptz NOT NULL,
    CONSTRAINT message_registry_tenant_key UNIQUE (id, tenant_id),
    UNIQUE (tenant_id, client_message_id)
);

ALTER TABLE finance.journals
    ADD CONSTRAINT journals_message_foreign_key
    FOREIGN KEY (message_id) REFERENCES messaging.message_registry(id);

CREATE TABLE messaging.messages (
    id uuid NOT NULL REFERENCES messaging.message_registry(id),
    tenant_id uuid NOT NULL REFERENCES identity.tenants(id),
    accepted_at timestamptz NOT NULL,
    client_reference text,
    sender_id text NOT NULL REFERENCES identity.senders(id),
    recipient text NOT NULL CHECK (recipient ~ '^989[0-9]{9}$'),
    body text NOT NULL CHECK (length(body) BETWEEN 1 AND 900),
    message_type text NOT NULL CHECK (message_type IN ('standard', 'otp', 'transactional', 'commitment', 'informational', 'advertising')),
    encoding text NOT NULL CHECK (encoding IN ('gsm7', 'ucs2')),
    segment_count integer NOT NULL CHECK (segment_count BETWEEN 1 AND 20),
    status text NOT NULL CHECK (status IN ('accepted', 'queued', 'submitting', 'submission_unknown', 'provider_accepted', 'provider_rejected', 'delivery_pending', 'delivered', 'failed', 'blacklisted', 'manual_review')),
    verification_state text NOT NULL DEFAULT 'provisional' CHECK (verification_state IN ('provisional', 'verified', 'manual_review')),
    financial_state text NOT NULL DEFAULT 'reserved' CHECK (financial_state IN ('reserved', 'charged', 'released', 'refunded', 'review')),
    provider_id text NOT NULL,
    provider_customer_id bigint NOT NULL DEFAULT nextval('messaging.provider_correlation_seq'),
    provider_message_id bigint,
    pricing_rule_id uuid NOT NULL REFERENCES finance.pricing_rules(id),
    pricing_rule_version text NOT NULL,
    pricing_breakdown jsonb NOT NULL,
    reserved_toman bigint NOT NULL CHECK (reserved_toman >= 0),
    charged_toman bigint NOT NULL DEFAULT 0 CHECK (charged_toman >= 0),
    refunded_toman bigint NOT NULL DEFAULT 0 CHECK (refunded_toman >= 0),
    provider_retry_count integer NOT NULL DEFAULT 0 CHECK (provider_retry_count BETWEEN 0 AND 10),
    validity_period_seconds integer NOT NULL DEFAULT 0 CHECK (validity_period_seconds BETWEEN 0 AND 172800),
    submitted_at timestamptz,
    provider_accepted_at timestamptz,
    last_status_at timestamptz,
    delivered_at timestamptz,
    next_attempt_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    next_status_poll_at timestamptz,
    verification_deadline timestamptz,
    lease_owner text,
    lease_expires_at timestamptz,
    submit_attempts integer NOT NULL DEFAULT 0 CHECK (submit_attempts >= 0),
    last_error_code text,
    finance_review boolean NOT NULL DEFAULT false,
    PRIMARY KEY (id, accepted_at),
    CONSTRAINT messages_registry_tenant_fk
        FOREIGN KEY (id, tenant_id)
        REFERENCES messaging.message_registry(id, tenant_id),
    CONSTRAINT messages_tenant_sender_fk
        FOREIGN KEY (tenant_id, sender_id)
        REFERENCES identity.tenant_senders(tenant_id, sender_id)
) PARTITION BY RANGE (accepted_at);

CREATE INDEX messages_tenant_keyset ON messaging.messages (tenant_id, accepted_at DESC, id DESC);
CREATE INDEX messages_report_filter ON messaging.messages (tenant_id, provider_id, message_type, sender_id, status, accepted_at DESC);
CREATE INDEX messages_submission_claim ON messaging.messages (next_attempt_at) WHERE status IN ('queued', 'submitting');
CREATE INDEX messages_status_claim ON messaging.messages (next_status_poll_at) WHERE status IN ('provider_accepted', 'delivery_pending', 'submission_unknown');

CREATE TABLE messaging.idempotency_requests (
    tenant_id uuid NOT NULL REFERENCES identity.tenants(id),
    key text NOT NULL CHECK (length(key) BETWEEN 16 AND 128),
    request_hash text NOT NULL CHECK (request_hash ~ '^[0-9a-f]{64}$'),
    response jsonb,
    created_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    completed_at timestamptz,
    PRIMARY KEY (tenant_id, key)
);

CREATE TABLE finance.message_allocations (
    message_id uuid NOT NULL REFERENCES messaging.message_registry(id),
    reservation_journal_id uuid NOT NULL REFERENCES finance.journals(id),
    settlement_journal_id uuid REFERENCES finance.journals(id),
    refund_journal_id uuid REFERENCES finance.journals(id),
    amount_toman bigint NOT NULL CHECK (amount_toman >= 0),
    PRIMARY KEY (message_id)
);

CREATE TABLE provider.attempts (
    id uuid NOT NULL DEFAULT gen_random_uuid(),
    message_id uuid NOT NULL,
    message_accepted_at timestamptz NOT NULL,
    started_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    finished_at timestamptz,
    attempt_number integer NOT NULL CHECK (attempt_number > 0),
    outcome text NOT NULL CHECK (outcome IN ('started', 'accepted', 'rejected', 'retryable_failure', 'ambiguous', 'reconciled')),
    http_status integer,
    provider_code text,
    safe_detail text,
    PRIMARY KEY (id, started_at),
    FOREIGN KEY (message_id, message_accepted_at) REFERENCES messaging.messages(id, accepted_at)
) PARTITION BY RANGE (started_at);

CREATE INDEX attempts_message ON provider.attempts (message_id, attempt_number);

CREATE TABLE provider.status_observations (
    id uuid NOT NULL DEFAULT gen_random_uuid(),
    message_id uuid NOT NULL,
    message_accepted_at timestamptz NOT NULL,
    observed_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    raw_status text NOT NULL,
    raw_code integer,
    normalized_status text NOT NULL,
    source text NOT NULL CHECK (source IN ('customer_id', 'message_id', 'archive_customer_id', 'archive_message_id', 'submission')),
    provider_observed_at timestamptz,
    PRIMARY KEY (id, observed_at),
    FOREIGN KEY (message_id, message_accepted_at) REFERENCES messaging.messages(id, accepted_at)
) PARTITION BY RANGE (observed_at);

CREATE INDEX status_observations_message ON provider.status_observations (message_id, observed_at DESC);

CREATE TABLE messaging.inbound_messages (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    tenant_id uuid NOT NULL REFERENCES identity.tenants(id),
    sender_id text NOT NULL REFERENCES identity.senders(id),
    provider_id text NOT NULL,
    provider_message_id bigint NOT NULL,
    from_number text NOT NULL,
    body text NOT NULL,
    received_at timestamptz NOT NULL,
    created_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    seen_at timestamptz,
    UNIQUE (provider_id, provider_message_id),
    CONSTRAINT inbound_tenant_sender_fk
        FOREIGN KEY (tenant_id, sender_id)
        REFERENCES identity.tenant_senders(tenant_id, sender_id)
);

CREATE INDEX inbound_tenant_keyset ON messaging.inbound_messages (tenant_id, received_at DESC, id DESC);
CREATE INDEX inbound_sender_filter ON messaging.inbound_messages (tenant_id, sender_id, from_number, received_at DESC);

CREATE TABLE integration.outbox (
    id uuid PRIMARY KEY,
    event_type text NOT NULL,
    aggregate_id uuid NOT NULL,
    partition_key text NOT NULL,
    payload jsonb NOT NULL,
    occurred_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    published_at timestamptz,
    lease_owner text,
    lease_expires_at timestamptz,
    attempts integer NOT NULL DEFAULT 0,
    last_error_code text
);

CREATE INDEX outbox_unpublished ON integration.outbox (occurred_at, id) WHERE published_at IS NULL;

CREATE TABLE integration.inbox (
    consumer_name text NOT NULL,
    event_id uuid NOT NULL,
    processed_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY (consumer_name, event_id)
);

CREATE TABLE integration.dead_letters (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    event_id uuid,
    topic text NOT NULL,
    reason_code text NOT NULL,
    payload jsonb NOT NULL,
    failed_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    resolved_at timestamptz,
    operator text,
    resolution text
);

CREATE TABLE integration.process_leases (
    role text PRIMARY KEY,
    owner text NOT NULL,
    expires_at timestamptz NOT NULL,
    updated_at timestamptz NOT NULL DEFAULT clock_timestamp()
);

CREATE FUNCTION messaging.ensure_monthly_partition(parent_name text, month_start date) RETURNS void
LANGUAGE plpgsql AS $$
DECLARE
    qualified text;
    partition_name text;
    next_month date := month_start + interval '1 month';
BEGIN
    IF parent_name NOT IN ('messages', 'attempts', 'status_observations') THEN
        RAISE EXCEPTION 'unsupported partitioned table';
    END IF;
    IF month_start <> date_trunc('month', month_start)::date THEN
        RAISE EXCEPTION 'partition must start at a month boundary';
    END IF;
    IF parent_name = 'messages' THEN
        qualified := 'messaging.messages';
        partition_name := 'messaging.messages_' || to_char(month_start, 'YYYY_MM');
    ELSIF parent_name = 'attempts' THEN
        qualified := 'provider.attempts';
        partition_name := 'provider.attempts_' || to_char(month_start, 'YYYY_MM');
    ELSE
        qualified := 'provider.status_observations';
        partition_name := 'provider.status_observations_' || to_char(month_start, 'YYYY_MM');
    END IF;
    EXECUTE format('CREATE TABLE IF NOT EXISTS %s PARTITION OF %s FOR VALUES FROM (%L) TO (%L)',
                   partition_name, qualified, month_start, next_month);
END;
$$;

DO $$
DECLARE
    month date;
BEGIN
    FOR month IN SELECT generate_series(date_trunc('month', current_date)::date - interval '1 month',
                                       date_trunc('month', current_date)::date + interval '2 months',
                                       interval '1 month') LOOP
        PERFORM messaging.ensure_monthly_partition('messages', month);
        PERFORM messaging.ensure_monthly_partition('attempts', month);
        PERFORM messaging.ensure_monthly_partition('status_observations', month);
    END LOOP;
END;
$$;
