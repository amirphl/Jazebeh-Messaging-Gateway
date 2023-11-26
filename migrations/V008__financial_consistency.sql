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

    IF p_operation IN ('settlement', 'release', 'refund') THEN
        IF NOT EXISTS (
            SELECT 1 FROM finance.message_allocations a
            JOIN messaging.message_registry m ON m.id = a.message_id
            JOIN messaging.messages msg ON msg.id = m.id AND msg.tenant_id = m.tenant_id
            JOIN finance.journals r ON r.id = a.reservation_journal_id
            WHERE a.message_id = p_message_id AND m.tenant_id = p_tenant_id
              AND r.tenant_id = p_tenant_id AND r.operation = 'reservation'
              AND a.amount_toman = -p_reserved_delta::numeric
              AND msg.financial_state = 'reserved' AND msg.reserved_toman = a.amount_toman
              AND r.reserved_delta_toman = (SELECT sum(other.amount_toman::numeric)
                  FROM finance.message_allocations other WHERE other.reservation_journal_id = r.id)
        ) THEN
            RAISE EXCEPTION 'message operation requires its funded allocation';
        END IF;
        IF EXISTS (SELECT 1 FROM finance.journals
                   WHERE message_id = p_message_id
                     AND operation IN ('settlement', 'release', 'refund')) THEN
            RAISE EXCEPTION 'message allocation already finalized';
        END IF;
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
       OR new_available + new_reserved > 9223372036854775807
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
    PERFORM set_config('jazebeh.finance_write', 'off', true);
    RETURN journal_id;
END;
$$;


CREATE FUNCTION finance.guard_price_snapshot() RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN
    IF (NEW.pricing_rule_id, NEW.pricing_rule_version, NEW.pricing_breakdown, NEW.reserved_toman)
       IS DISTINCT FROM
       (OLD.pricing_rule_id, OLD.pricing_rule_version, OLD.pricing_breakdown, OLD.reserved_toman) THEN
        RAISE EXCEPTION 'message price snapshots are immutable';
    END IF;
    RETURN NEW;
END;
$$;
CREATE TRIGGER messages_price_snapshot_immutable BEFORE UPDATE ON messaging.messages
FOR EACH ROW EXECUTE FUNCTION finance.guard_price_snapshot();

CREATE FUNCTION finance.check_wallet_projection() RETURNS trigger LANGUAGE plpgsql AS $$
DECLARE
    wallet finance.wallets%ROWTYPE;
    available numeric;
    reserved numeric;
BEGIN
    SELECT * INTO wallet FROM finance.wallets WHERE tenant_id = NEW.tenant_id;
    SELECT coalesce(sum(CASE WHEN a.kind = 'available' THEN e.debit_toman::numeric - e.credit_toman ELSE 0 END), 0),
           coalesce(sum(CASE WHEN a.kind = 'reserved' THEN e.debit_toman::numeric - e.credit_toman ELSE 0 END), 0)
      INTO available, reserved
      FROM finance.accounts a JOIN finance.entries e ON e.account_id = a.id
      WHERE a.tenant_id = NEW.tenant_id;
    IF wallet.tenant_id IS NULL OR wallet.available_toman <> available OR wallet.reserved_toman <> reserved THEN
        RAISE EXCEPTION 'wallet projection differs from ledger';
    END IF;
    RETURN NULL;
END;
$$;
CREATE CONSTRAINT TRIGGER wallet_matches_ledger AFTER INSERT OR UPDATE ON finance.wallets
DEFERRABLE INITIALLY DEFERRED FOR EACH ROW EXECUTE FUNCTION finance.check_wallet_projection();
CREATE CONSTRAINT TRIGGER journal_matches_wallet AFTER INSERT ON finance.journals
DEFERRABLE INITIALLY DEFERRED FOR EACH ROW EXECUTE FUNCTION finance.check_wallet_projection();

CREATE FUNCTION finance.check_journal_entries() RETURNS trigger LANGUAGE plpgsql AS $$
DECLARE
    debit numeric;
    credit numeric;
    available numeric;
    reserved numeric;
    foreign_entries bigint;
    entry_count bigint;
BEGIN
    SELECT count(*), coalesce(sum(e.debit_toman::numeric), 0), coalesce(sum(e.credit_toman::numeric), 0),
           coalesce(sum(CASE WHEN a.kind = 'available' THEN e.debit_toman::numeric - e.credit_toman ELSE 0 END), 0),
           coalesce(sum(CASE WHEN a.kind = 'reserved' THEN e.debit_toman::numeric - e.credit_toman ELSE 0 END), 0),
           count(*) FILTER (WHERE a.tenant_id <> NEW.tenant_id)
      INTO entry_count, debit, credit, available, reserved, foreign_entries
      FROM finance.entries e JOIN finance.accounts a ON a.id = e.account_id WHERE e.journal_id = NEW.id;
    IF entry_count < 2 OR debit <> credit OR foreign_entries <> 0 OR
       available <> NEW.available_delta_toman OR reserved <> NEW.reserved_delta_toman THEN
        RAISE EXCEPTION 'journal entries do not match a balanced journal';
    END IF;
    RETURN NULL;
END;
$$;
CREATE CONSTRAINT TRIGGER journal_entries_balanced AFTER INSERT ON finance.journals
DEFERRABLE INITIALLY DEFERRED FOR EACH ROW EXECUTE FUNCTION finance.check_journal_entries();

CREATE FUNCTION finance.guard_entry_insert() RETURNS trigger LANGUAGE plpgsql AS $$
BEGIN
    IF NOT EXISTS (SELECT 1 FROM finance.journals WHERE id = NEW.journal_id
                   AND xmin = pg_current_xact_id()::text::xid) THEN
        RAISE EXCEPTION 'entries may only be added when the journal is created';
    END IF;
    RETURN NEW;
END;
$$;
CREATE TRIGGER entries_insert_with_journal BEFORE INSERT ON finance.entries
FOR EACH ROW EXECUTE FUNCTION finance.guard_entry_insert();

-- A replaceable policy need not use a row in the database tariff table.
ALTER TABLE messaging.messages ALTER COLUMN pricing_rule_id DROP NOT NULL;

CREATE UNIQUE INDEX journals_one_message_finalization
ON finance.journals(message_id)
WHERE operation IN ('settlement', 'release', 'refund');

CREATE TRIGGER wallets_prevent_delete BEFORE DELETE ON finance.wallets
FOR EACH ROW EXECUTE FUNCTION audit.prevent_mutation();
