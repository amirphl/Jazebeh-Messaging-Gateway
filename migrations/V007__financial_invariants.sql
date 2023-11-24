CREATE OR REPLACE FUNCTION finance.post_journal(
    p_tenant_id uuid,
    p_operation text,
    p_reference text,
    p_available_delta bigint,
    p_reserved_delta bigint,
    p_metadata jsonb DEFAULT '{}'::jsonb,
    p_message_id uuid DEFAULT NULL
) RETURNS uuid
LANGUAGE plpgsql AS $$
DECLARE
    journal_id uuid;
    existing_available bigint;
    existing_reserved bigint;
    existing_message uuid;
    new_available numeric;
    new_reserved numeric;
    external_delta numeric;
    account_ids jsonb := '{}'::jsonb;
    account_kind text;
    account_id uuid;
    delta numeric;
BEGIN
    IF p_operation NOT IN ('top_up', 'reservation', 'settlement', 'release', 'refund', 'correction') THEN
        RAISE EXCEPTION 'invalid financial operation';
    END IF;
    IF p_available_delta = 0 AND p_reserved_delta = 0 THEN
        RAISE EXCEPTION 'empty financial operation';
    END IF;
    IF p_operation = 'top_up' AND
       (p_available_delta <= 0 OR p_reserved_delta <> 0 OR p_message_id IS NOT NULL) THEN
        RAISE EXCEPTION 'top_up must credit available funds only';
    END IF;
    IF p_operation = 'reservation' AND
       (p_available_delta >= 0 OR
        p_reserved_delta::numeric <> -p_available_delta::numeric OR
        p_message_id IS NOT NULL) THEN
        RAISE EXCEPTION 'reservation must move available funds to reserved funds';
    END IF;
    IF p_operation = 'settlement' AND
       (p_available_delta <> 0 OR p_reserved_delta >= 0 OR p_message_id IS NULL) THEN
        RAISE EXCEPTION 'settlement must consume reserved funds for a message';
    END IF;
    IF p_operation IN ('release', 'refund') AND
       (p_available_delta <= 0 OR
        p_reserved_delta::numeric <> -p_available_delta::numeric OR
        p_message_id IS NULL) THEN
        RAISE EXCEPTION 'release and refund must return reserved funds for a message';
    END IF;

    SELECT id, available_delta_toman, reserved_delta_toman, message_id
    INTO journal_id, existing_available, existing_reserved, existing_message
    FROM finance.journals
    WHERE tenant_id = p_tenant_id AND operation = p_operation AND reference = p_reference;
    IF FOUND THEN
        IF existing_available <> p_available_delta OR existing_reserved <> p_reserved_delta OR
           existing_message IS DISTINCT FROM p_message_id THEN
            RAISE EXCEPTION 'financial idempotency reference reused with a different operation'
                USING ERRCODE = '23505';
        END IF;
        RETURN journal_id;
    END IF;

    INSERT INTO finance.wallets(tenant_id) VALUES (p_tenant_id) ON CONFLICT DO NOTHING;
    SELECT available_toman, reserved_toman INTO new_available, new_reserved
    FROM finance.wallets WHERE tenant_id = p_tenant_id FOR UPDATE;

    SELECT id, available_delta_toman, reserved_delta_toman, message_id
    INTO journal_id, existing_available, existing_reserved, existing_message
    FROM finance.journals
    WHERE tenant_id = p_tenant_id AND operation = p_operation AND reference = p_reference;
    IF FOUND THEN
        IF existing_available <> p_available_delta OR existing_reserved <> p_reserved_delta OR
           existing_message IS DISTINCT FROM p_message_id THEN
            RAISE EXCEPTION 'financial idempotency reference reused with a different operation'
                USING ERRCODE = '23505';
        END IF;
        RETURN journal_id;
    END IF;

    new_available := new_available + p_available_delta;
    new_reserved := new_reserved + p_reserved_delta;
    external_delta := -(p_available_delta::numeric + p_reserved_delta::numeric);
    IF new_available < 0 THEN
        RAISE EXCEPTION 'insufficient available balance' USING ERRCODE = 'P0002';
    END IF;
    IF new_reserved < 0 THEN
        RAISE EXCEPTION 'insufficient reserved balance' USING ERRCODE = 'P0003';
    END IF;
    IF new_available > 9223372036854775807 OR new_reserved > 9223372036854775807
       OR abs(external_delta) > 9223372036854775807 THEN
        RAISE EXCEPTION 'financial arithmetic overflow' USING ERRCODE = '22003';
    END IF;

    INSERT INTO finance.journals(
        tenant_id, operation, reference, available_delta_toman,
        reserved_delta_toman, message_id, metadata
    ) VALUES (
        p_tenant_id, p_operation, p_reference, p_available_delta,
        p_reserved_delta, p_message_id, p_metadata
    ) RETURNING id INTO journal_id;

    FOREACH account_kind IN ARRAY ARRAY['available', 'reserved', 'external'] LOOP
        INSERT INTO finance.accounts(tenant_id, kind) VALUES (p_tenant_id, account_kind)
        ON CONFLICT (tenant_id, kind) DO UPDATE SET kind = EXCLUDED.kind
        RETURNING id INTO account_id;
        account_ids := jsonb_set(account_ids, ARRAY[account_kind], to_jsonb(account_id::text));
    END LOOP;

    FOREACH account_kind IN ARRAY ARRAY['available', 'reserved', 'external'] LOOP
        delta := CASE account_kind
            WHEN 'available' THEN p_available_delta::numeric
            WHEN 'reserved' THEN p_reserved_delta::numeric
            ELSE external_delta END;
        IF delta <> 0 THEN
            INSERT INTO finance.entries(journal_id, account_id, debit_toman, credit_toman)
            VALUES (
                journal_id,
                (account_ids ->> account_kind)::uuid,
                CASE WHEN delta > 0 THEN delta::bigint ELSE 0 END,
                CASE WHEN delta < 0 THEN (-delta)::bigint ELSE 0 END
            );
        END IF;
    END LOOP;

    PERFORM set_config('jazebeh.finance_write', 'on', true);
    UPDATE finance.wallets
    SET available_toman = new_available::bigint,
        reserved_toman = new_reserved::bigint,
        version = version + 1,
        updated_at = clock_timestamp()
    WHERE tenant_id = p_tenant_id;
    RETURN journal_id;
END;
$$;
