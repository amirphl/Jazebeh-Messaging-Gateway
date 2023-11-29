-- Retain replay coordinates without retaining untrusted or sensitive Kafka payloads.
ALTER TABLE integration.dead_letters
    ADD COLUMN kafka_partition integer,
    ADD COLUMN kafka_offset bigint;
ALTER TABLE integration.dead_letters
    ADD CONSTRAINT dead_letters_kafka_position_unique UNIQUE (topic, kafka_partition, kafka_offset);

CREATE INDEX outbox_pending_key_order ON integration.outbox
    (partition_key, event_type, occurred_at, id)
    WHERE published_at IS NULL AND dead_lettered_at IS NULL;
