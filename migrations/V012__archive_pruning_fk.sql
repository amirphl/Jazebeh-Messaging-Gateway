-- Archive pruning detaches and drops monthly messaging.messages partitions.
-- provider.attempts and provider.status_observations are partitioned by their
-- own timestamps (started_at/observed_at), so a message accepted in one month
-- can be referenced by attempts or status observations in a later month:
-- terminal messages remain pollable after settlement, and submission or
-- verification can straddle a month boundary. Their foreign keys must therefore
-- reference the permanent message registry, which is retained after pruning,
-- rather than the pruned message partitions.

ALTER TABLE provider.attempts
    DROP CONSTRAINT attempts_message_id_message_accepted_at_fkey;

ALTER TABLE provider.attempts
    ADD CONSTRAINT attempts_message_fk
    FOREIGN KEY (message_id) REFERENCES messaging.message_registry(id);

ALTER TABLE provider.status_observations
    DROP CONSTRAINT status_observations_message_id_message_accepted_at_fkey;

ALTER TABLE provider.status_observations
    ADD CONSTRAINT status_observations_message_fk
    FOREIGN KEY (message_id) REFERENCES messaging.message_registry(id);
