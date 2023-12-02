ALTER TABLE archive.catalog
    ADD COLUMN source_counts jsonb NOT NULL DEFAULT '{}'::jsonb,
    ADD COLUMN archive_counts jsonb NOT NULL DEFAULT '{}'::jsonb,
    ADD COLUMN representative_queries jsonb NOT NULL DEFAULT '{}'::jsonb;

ALTER TABLE archive.messages
    ADD COLUMN provider_customer_id bigint,
    ADD COLUMN terminal_status_at timestamptz;
ALTER TABLE archive.provider_attempts ADD COLUMN safe_detail text;
ALTER TABLE archive.status_observations ADD COLUMN provider_observed_at timestamptz;

CREATE TABLE archive.job_leases (
    partition_name text PRIMARY KEY REFERENCES archive.catalog(partition_name) ON DELETE CASCADE,
    owner text NOT NULL,
    expires_at timestamptz NOT NULL,
    updated_at timestamptz NOT NULL DEFAULT clock_timestamp()
);

CREATE INDEX messages_report_filter_v2 ON messaging.messages
    (tenant_id, provider_id, message_type, sender_id, status, client_reference,
     accepted_at DESC, id DESC);
CREATE INDEX archive_messages_filter_v2 ON archive.messages
    (tenant_id, provider_id, message_type, sender_id, status, client_reference,
     accepted_at DESC, id DESC);
CREATE INDEX attempts_export_keyset ON provider.attempts (started_at, id);
CREATE INDEX status_observations_export_keyset ON provider.status_observations (observed_at, id);
CREATE INDEX inbound_export_keyset ON messaging.inbound_messages (received_at, id);
CREATE INDEX archive_attempts_message ON archive.provider_attempts (message_id, started_at, id);
CREATE INDEX archive_status_message ON archive.status_observations (message_id, observed_at, id);
CREATE INDEX archive_inbound_keyset ON archive.inbound_messages
    (tenant_id, received_at DESC, id DESC);

CREATE OR REPLACE FUNCTION reporting.refresh_rollups(p_from timestamptz, p_to timestamptz)
RETURNS void LANGUAGE sql AS $$
    INSERT INTO reporting.daily_rollups(
        tenant_id, day, provider_id, message_type, sender_id, status,
        total_messages, charged_toman, refunded_toman, refreshed_at
    )
    SELECT m.tenant_id, m.accepted_at::date, m.provider_id, m.message_type, m.sender_id, m.status,
           count(*)::bigint,
           coalesce(sum(-settlement.reserved_delta_toman), 0)::bigint,
           coalesce(sum(-refund.reserved_delta_toman), 0)::bigint,
           clock_timestamp()
    FROM messaging.messages m
    LEFT JOIN finance.journals settlement
      ON settlement.message_id = m.id AND settlement.operation = 'settlement'
    LEFT JOIN finance.journals refund
      ON refund.message_id = m.id AND refund.operation = 'refund'
    WHERE m.accepted_at >= p_from AND m.accepted_at < p_to
    GROUP BY m.tenant_id, m.accepted_at::date, m.provider_id, m.message_type, m.sender_id, m.status
    ON CONFLICT (tenant_id, day, provider_id, message_type, sender_id, status)
    DO UPDATE SET total_messages = EXCLUDED.total_messages,
                  charged_toman = EXCLUDED.charged_toman,
                  refunded_toman = EXCLUDED.refunded_toman,
                  refreshed_at = EXCLUDED.refreshed_at;

    INSERT INTO reporting.monthly_rollups(
        tenant_id, month, provider_id, message_type, sender_id, status,
        total_messages, charged_toman, refunded_toman, refreshed_at
    )
    SELECT m.tenant_id, date_trunc('month', m.accepted_at)::date,
           m.provider_id, m.message_type, m.sender_id, m.status,
           count(*)::bigint,
           coalesce(sum(-settlement.reserved_delta_toman), 0)::bigint,
           coalesce(sum(-refund.reserved_delta_toman), 0)::bigint,
           clock_timestamp()
    FROM messaging.messages m
    LEFT JOIN finance.journals settlement
      ON settlement.message_id = m.id AND settlement.operation = 'settlement'
    LEFT JOIN finance.journals refund
      ON refund.message_id = m.id AND refund.operation = 'refund'
    WHERE m.accepted_at >= p_from AND m.accepted_at < p_to
    GROUP BY m.tenant_id, date_trunc('month', m.accepted_at)::date,
             m.provider_id, m.message_type, m.sender_id, m.status
    ON CONFLICT (tenant_id, month, provider_id, message_type, sender_id, status)
    DO UPDATE SET total_messages = EXCLUDED.total_messages,
                  charged_toman = EXCLUDED.charged_toman,
                  refunded_toman = EXCLUDED.refunded_toman,
                  refreshed_at = EXCLUDED.refreshed_at;
$$;
