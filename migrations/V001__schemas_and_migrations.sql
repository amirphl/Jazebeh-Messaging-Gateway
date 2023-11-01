CREATE SCHEMA identity;
CREATE SCHEMA messaging;
CREATE SCHEMA provider;
CREATE SCHEMA finance;
CREATE SCHEMA reporting;
CREATE SCHEMA archive;
CREATE SCHEMA audit;

CREATE FUNCTION integration.rfc3339(value timestamptz) RETURNS text
LANGUAGE sql IMMUTABLE AS $$
    SELECT to_char(value AT TIME ZONE 'UTC', 'YYYY-MM-DD"T"HH24:MI:SS.US"Z"');
$$;

CREATE TABLE audit.records (
    id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
    occurred_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    operator text NOT NULL CHECK (length(operator) BETWEEN 1 AND 128),
    reason text NOT NULL CHECK (length(reason) BETWEEN 1 AND 1000),
    action text NOT NULL CHECK (length(action) BETWEEN 1 AND 128),
    entity_type text NOT NULL,
    entity_id text NOT NULL,
    tenant_id uuid,
    details jsonb NOT NULL DEFAULT '{}'::jsonb
);

CREATE FUNCTION audit.prevent_mutation() RETURNS trigger
LANGUAGE plpgsql AS $$
BEGIN
    RAISE EXCEPTION '% is immutable', TG_TABLE_NAME;
END;
$$;

CREATE TRIGGER records_immutable
BEFORE UPDATE OR DELETE ON audit.records
FOR EACH ROW EXECUTE FUNCTION audit.prevent_mutation();

CREATE TABLE integration.schema_migrations (
    version text PRIMARY KEY,
    description text NOT NULL,
    checksum text NOT NULL CHECK (checksum ~ '^[0-9a-f]{64}$'),
    applied_at timestamptz NOT NULL DEFAULT clock_timestamp(),
    execution_ms integer NOT NULL CHECK (execution_ms >= 0)
);
