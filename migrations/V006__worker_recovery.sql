ALTER TABLE integration.outbox ADD COLUMN dead_lettered_at timestamptz;

DROP INDEX integration.outbox_unpublished;
CREATE INDEX outbox_unpublished ON integration.outbox (occurred_at, id)
    WHERE published_at IS NULL AND dead_lettered_at IS NULL;

DROP INDEX messaging.messages_status_claim;
CREATE INDEX messages_status_claim ON messaging.messages (next_status_poll_at)
    WHERE status IN ('provider_accepted', 'delivery_pending', 'submission_unknown', 'delivered');

CREATE UNIQUE INDEX tenant_senders_one_active_assignment
    ON identity.tenant_senders(sender_id) WHERE revoked_at IS NULL;

CREATE TABLE integration.inbound_cursors (
    provider_id text PRIMARY KEY,
    last_provider_message_id bigint NOT NULL DEFAULT 0 CHECK (last_provider_message_id >= 0),
    last_received_at timestamptz,
    updated_at timestamptz NOT NULL DEFAULT clock_timestamp()
);

CREATE TABLE integration.worker_metrics (
    role text NOT NULL,
    owner text NOT NULL,
    metric text NOT NULL,
    value_text text NOT NULL,
    observed_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY (role, metric)
);
