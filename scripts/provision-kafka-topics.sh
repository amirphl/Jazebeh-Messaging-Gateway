#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 2 || ! -r "$2" ]]; then
    echo "Usage: $0 <bootstrap-server> <client-properties-file>" >&2
    exit 2
fi

# The properties file must contain the authenticated TLS/SASL admin settings.
topics_command="${KAFKA_TOPICS_BIN:-kafka-topics.sh}"
for topic in jazebeh.message.submit jazebeh.message.status.changed jazebeh.integration.dead-letter; do
    "${topics_command}" --bootstrap-server "$1" --command-config "$2" \
        --create --if-not-exists --topic "${topic}" --partitions 12 --replication-factor 1
done
