ALTER TABLE messaging.messages ADD COLUMN terminal_status_at timestamptz;

CREATE FUNCTION integration.provider_timestamp(value text, provider_timezone text)
RETURNS timestamptz
LANGUAGE sql STABLE AS $$
    SELECT CASE
        WHEN value IS NULL OR btrim(value) = '' THEN NULL
        WHEN value ~ '([zZ]|[+-][0-9]{2}:?[0-9]{2})$' THEN value::timestamptz
        ELSE value::timestamp AT TIME ZONE provider_timezone
    END;
$$;

DROP INDEX messaging.messages_status_claim;
CREATE INDEX messages_status_claim ON messaging.messages (next_status_poll_at)
    WHERE status IN (
        'provider_accepted', 'delivery_pending', 'submission_unknown',
        'delivered', 'failed', 'blacklisted', 'provider_rejected'
    );

CREATE INDEX messages_refund_claim
ON messaging.messages (tenant_id, accepted_at, id)
    WHERE status IN ('failed', 'blacklisted', 'provider_rejected')
      AND verification_state = 'verified'
      AND financial_state = 'reserved';
