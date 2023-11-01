CREATE TABLE identity.tenants (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    name text NOT NULL CHECK (length(name) BETWEEN 1 AND 200),
    status text NOT NULL DEFAULT 'active' CHECK (status IN ('active', 'disabled')),
    created_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    updated_at timestamptz NOT NULL DEFAULT clock_timestamp()
);

CREATE TABLE identity.api_keys (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    tenant_id uuid NOT NULL REFERENCES identity.tenants(id),
    name text NOT NULL CHECK (length(name) BETWEEN 1 AND 128),
    prefix text NOT NULL UNIQUE CHECK (length(prefix) BETWEEN 12 AND 24),
    salt bytea NOT NULL CHECK (length(salt) = 16),
    key_hash bytea NOT NULL CHECK (length(key_hash) = 32),
    requests_per_second integer NOT NULL CHECK (requests_per_second BETWEEN 1 AND 1000000),
    burst integer NOT NULL CHECK (burst BETWEEN 1 AND 1000000),
    created_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    expires_at timestamptz,
    revoked_at timestamptz,
    last_used_at timestamptz,
    UNIQUE (tenant_id, name)
);

CREATE TABLE identity.api_key_scopes (
    api_key_id uuid NOT NULL REFERENCES identity.api_keys(id) ON DELETE CASCADE,
    scope text NOT NULL CHECK (scope IN (
        'messages:send', 'messages:read', 'senders:read',
        'account:read', 'reports:read', 'inbound:read'
    )),
    PRIMARY KEY (api_key_id, scope)
);

CREATE TABLE identity.senders (
    id text PRIMARY KEY CHECK (length(id) BETWEEN 1 AND 64),
    provider_number text NOT NULL UNIQUE CHECK (provider_number ~ '^98[0-9]+$'),
    label text NOT NULL CHECK (length(label) BETWEEN 1 AND 200),
    status text NOT NULL DEFAULT 'active' CHECK (status IN ('active', 'disabled')),
    created_at timestamptz NOT NULL DEFAULT clock_timestamp()
);

CREATE TABLE identity.tenant_senders (
    tenant_id uuid NOT NULL REFERENCES identity.tenants(id),
    sender_id text NOT NULL REFERENCES identity.senders(id),
    assigned_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    revoked_at timestamptz,
    PRIMARY KEY (tenant_id, sender_id)
);

CREATE TABLE identity.provider_bindings (
    tenant_id uuid NOT NULL REFERENCES identity.tenants(id),
    channel text NOT NULL CHECK (channel = 'sms'),
    provider_id text NOT NULL CHECK (provider_id = 'candoo'),
    updated_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    PRIMARY KEY (tenant_id, channel)
);

CREATE TABLE identity.ip_rate_limits (
    name text PRIMARY KEY CHECK (name = 'default'),
    requests_per_second integer NOT NULL CHECK (requests_per_second BETWEEN 1 AND 1000000),
    burst integer NOT NULL CHECK (burst BETWEEN 1 AND 1000000)
);

CREATE TABLE finance.pricing_rules (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    tenant_id uuid NOT NULL REFERENCES identity.tenants(id),
    provider_id text NOT NULL,
    channel text NOT NULL CHECK (channel = 'sms'),
    message_type text,
    sender_id text REFERENCES identity.senders(id),
    encoding text NOT NULL CHECK (encoding IN ('gsm7', 'ucs2', 'any')),
    amount_per_segment_toman bigint NOT NULL CHECK (amount_per_segment_toman > 0),
    rule_version text NOT NULL CHECK (length(rule_version) BETWEEN 1 AND 128),
    breakdown jsonb NOT NULL DEFAULT '{}'::jsonb,
    effective_from timestamptz NOT NULL,
    effective_to timestamptz,
    created_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    CHECK (effective_to IS NULL OR effective_to > effective_from)
);

CREATE INDEX pricing_rules_lookup
ON finance.pricing_rules (tenant_id, provider_id, channel, effective_from, effective_to);

CREATE TABLE finance.wallets (
    tenant_id uuid PRIMARY KEY REFERENCES identity.tenants(id),
    available_toman bigint NOT NULL DEFAULT 0 CHECK (available_toman >= 0),
    reserved_toman bigint NOT NULL DEFAULT 0 CHECK (reserved_toman >= 0),
    version bigint NOT NULL DEFAULT 0,
    updated_at timestamptz NOT NULL DEFAULT clock_timestamp()
);

CREATE TABLE finance.accounts (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    tenant_id uuid NOT NULL REFERENCES identity.tenants(id),
    kind text NOT NULL CHECK (kind IN ('available', 'reserved', 'external')),
    UNIQUE (tenant_id, kind)
);

CREATE TABLE finance.journals (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    tenant_id uuid NOT NULL REFERENCES identity.tenants(id),
    operation text NOT NULL CHECK (operation IN ('top_up', 'reservation', 'settlement', 'release', 'refund', 'correction')),
    reference text NOT NULL CHECK (length(reference) BETWEEN 1 AND 200),
    available_delta_toman bigint NOT NULL,
    reserved_delta_toman bigint NOT NULL,
    message_id uuid,
    metadata jsonb NOT NULL DEFAULT '{}'::jsonb,
    created_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    UNIQUE (tenant_id, operation, reference)
);

CREATE TABLE finance.entries (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    journal_id uuid NOT NULL REFERENCES finance.journals(id),
    account_id uuid NOT NULL REFERENCES finance.accounts(id),
    debit_toman bigint NOT NULL DEFAULT 0 CHECK (debit_toman >= 0),
    credit_toman bigint NOT NULL DEFAULT 0 CHECK (credit_toman >= 0),
    created_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    CHECK ((debit_toman > 0 AND credit_toman = 0) OR (credit_toman > 0 AND debit_toman = 0))
);

CREATE INDEX entries_journal ON finance.entries(journal_id);
CREATE INDEX entries_account ON finance.entries(account_id, created_at, id);

CREATE TRIGGER journals_immutable
BEFORE UPDATE OR DELETE ON finance.journals
FOR EACH ROW EXECUTE FUNCTION audit.prevent_mutation();
CREATE TRIGGER entries_immutable
BEFORE UPDATE OR DELETE ON finance.entries
FOR EACH ROW EXECUTE FUNCTION audit.prevent_mutation();

CREATE FUNCTION finance.guard_wallet_update() RETURNS trigger
LANGUAGE plpgsql AS $$
BEGIN
    IF current_setting('jazebeh.finance_write', true) IS DISTINCT FROM 'on' THEN
        RAISE EXCEPTION 'wallet projection changes require a balanced journal';
    END IF;
    RETURN NEW;
END;
$$;

CREATE TRIGGER wallets_require_journal
BEFORE UPDATE ON finance.wallets
FOR EACH ROW EXECUTE FUNCTION finance.guard_wallet_update();
