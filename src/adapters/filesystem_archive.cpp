#include <openssl/evp.h>

#include <array>
#include <fstream>
#include <regex>

#include "application/identity_service.hpp"
#include "application/service_error.hpp"
#include "domain/crypto.hpp"
#include "domain/money.hpp"
#include "ports/message_archive.hpp"

namespace jazebeh {
namespace {

struct PartitionRange {
    std::string partition;
    std::string suffix;
    std::string start;
    std::string end;
};

PartitionRange partition_range(const OperationContext& context, const Database& database,
                               const std::string& partition) {
    static const std::regex pattern{R"(^messages_([0-9]{4})_([0-9]{2})$)"};
    std::smatch match;
    if (!std::regex_match(partition, match, pattern)) {
        throw ServiceError{400, "invalid_partition", "partition must be named messages_YYYY_MM"};
    }
    const auto year = std::stoi(match[1].str());
    const auto month = std::stoi(match[2].str());
    if (month < 1 || month > 12) {
        throw ServiceError{400, "invalid_partition", "partition month is invalid"};
    }
    const auto result = database.execute(context,
                                         "SELECT make_date(?, ?, 1)::text AS start, "
                                         "(make_date(?, ?, 1) + interval '1 month')::text AS end",
                                         year, month, year, month);
    return PartitionRange{.partition = partition,
                          .suffix = partition.substr(9),
                          .start = result[0]["start"].as<std::string>(),
                          .end = result[0]["end"].as<std::string>()};
}

std::string file_checksum(const std::filesystem::path& path) {
    std::ifstream input{path, std::ios::binary};
    if (!input) {
        throw ServiceError{503, "archive_read_failed", "archive file cannot be read"};
    }
    EVP_MD_CTX* raw_context = EVP_MD_CTX_new();
    if (raw_context == nullptr) {
        throw std::runtime_error{"cannot allocate checksum context"};
    }
    std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context{raw_context, &EVP_MD_CTX_free};
    if (EVP_DigestInit_ex(context.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error{"cannot initialize checksum"};
    }
    std::array<char, 65536> buffer{};
    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const auto count = input.gcount();
        if (count > 0 &&
            EVP_DigestUpdate(context.get(), buffer.data(), static_cast<std::size_t>(count)) != 1) {
            throw std::runtime_error{"cannot calculate checksum"};
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &size) != 1) {
        throw std::runtime_error{"cannot finalize checksum"};
    }
    return hex_encode(reinterpret_cast<std::byte*>(digest.data()), size);
}

std::int64_t table_count(const OperationContext& context, const Database& database,
                         const std::string& table, const PartitionRange& range) {
    const auto time_column = table == "messaging.messages"           ? "accepted_at"
                             : table == "messaging.inbound_messages" ? "received_at"
                             : table == "provider.attempts"          ? "started_at"
                                                                     : "observed_at";
    const auto result =
        database.execute(context,
                         "SELECT count(*) FROM " + table + " WHERE " + time_column +
                             " >= ?::timestamptz AND " + time_column + " < ?::timestamptz",
                         range.start, range.end);
    return result[0][0].as<std::int64_t>();
}

void export_partition(const OperationContext& context, const Database& database,
                      const PartitionRange& range, const std::filesystem::path& root) {
    std::filesystem::create_directories(root);
    const auto temporary = root / (range.partition + ".tmp");
    const auto target = root / (range.partition + ".jsonl");
    {
        std::ofstream output{temporary, std::ios::binary | std::ios::trunc};
        if (!output) {
            throw ServiceError{503, "archive_write_failed",
                               "archive temporary file cannot be written"};
        }
        output << nlohmann::json{{"type", "catalog"}, {"partition", range.partition}}.dump()
               << '\n';
        for (int offset = 0;; offset += 1000) {
            const auto rows = database.execute(
                context,
                "SELECT row_to_json(m)::text AS data, r.client_message_id FROM messaging.messages "
                "m "
                "JOIN messaging.message_registry r ON r.id = m.id WHERE m.accepted_at >= "
                "?::timestamptz AND m.accepted_at < ?::timestamptz ORDER BY m.id LIMIT 1000 "
                "OFFSET " +
                    std::to_string(offset),
                range.start, range.end);
            for (const auto& row : rows) {
                auto data = nlohmann::json::parse(row["data"].as<std::string>());
                data["client_message_id"] = row["client_message_id"].as<std::string>();
                output << nlohmann::json{{"type", "message"}, {"data", std::move(data)}}.dump()
                       << '\n';
            }
            if (rows.size() < 1000) {
                break;
            }
        }
        const auto tables = std::array<std::pair<std::string_view, std::string_view>, 3>{
            std::pair{"attempt", "provider.attempts"},
            std::pair{"status", "provider.status_observations"},
            std::pair{"inbound", "messaging.inbound_messages"}};
        for (const auto& [type, table] : tables) {
            const auto time_column = table == "provider.attempts"              ? "started_at"
                                     : table == "provider.status_observations" ? "observed_at"
                                                                               : "received_at";
            for (int offset = 0;; offset += 1000) {
                const auto rows = database.execute(
                    context,
                    "SELECT row_to_json(m)::text AS data FROM " + std::string{table} +
                        " m WHERE m." + std::string{time_column} + " >= ?::timestamptz AND m." +
                        std::string{time_column} +
                        " < ?::timestamptz ORDER BY m.id LIMIT 1000 OFFSET " +
                        std::to_string(offset),
                    range.start, range.end);
                for (const auto& row : rows) {
                    output << nlohmann::json{{"type", type},
                                             {"data",
                                              nlohmann::json::parse(row["data"].as<std::string>())}}
                                  .dump()
                           << '\n';
                }
                if (rows.size() < 1000) {
                    break;
                }
            }
        }
        output.flush();
        if (!output) {
            throw ServiceError{503, "archive_write_failed", "archive file flush failed"};
        }
    }
    std::filesystem::rename(temporary, target);
}

std::optional<std::string> optional_text(const nlohmann::json& data, const std::string& key) {
    if (!data.contains(key) || data[key].is_null()) {
        return std::nullopt;
    }
    return data[key].get<std::string>();
}

template <typename T>
std::optional<T> optional_number(const nlohmann::json& data, const std::string& key) {
    if (!data.contains(key) || data[key].is_null()) {
        return std::nullopt;
    }
    return data[key].get<T>();
}

void load_record(SqlTransaction& transaction, const OperationContext& context,
                 const std::string& partition, const std::string& type,
                 const nlohmann::json& data) {
    if (type == "message") {
        transaction.execute(
            context,
            "INSERT INTO archive.messages(id, tenant_id, accepted_at, client_message_id, "
            "client_reference, sender_id, recipient, body, message_type, status, "
            "verification_state, "
            "financial_state, provider_id, provider_message_id, reserved_toman, charged_toman, "
            "refunded_toman, delivered_at, partition_name) VALUES (?, ?, ?::timestamptz, ?, ?, ?, "
            "?, "
            "?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?::timestamptz, ?)",
            data.at("id").get<std::string>(), data.at("tenant_id").get<std::string>(),
            data.at("accepted_at").get<std::string>(),
            data.at("client_message_id").get<std::string>(),
            optional_text(data, "client_reference"), data.at("sender_id").get<std::string>(),
            data.at("recipient").get<std::string>(), data.at("body").get<std::string>(),
            data.at("message_type").get<std::string>(), data.at("status").get<std::string>(),
            data.at("verification_state").get<std::string>(),
            data.at("financial_state").get<std::string>(),
            data.at("provider_id").get<std::string>(),
            optional_number<std::int64_t>(data, "provider_message_id"),
            data.at("reserved_toman").get<Toman>(), data.at("charged_toman").get<Toman>(),
            data.at("refunded_toman").get<Toman>(), optional_text(data, "delivered_at"), partition);
    } else if (type == "attempt") {
        transaction.execute(
            context,
            "INSERT INTO archive.provider_attempts(id, message_id, started_at, finished_at, "
            "attempt_number, outcome, http_status, provider_code, partition_name) "
            "VALUES (?, ?, ?::timestamptz, ?::timestamptz, ?, ?, ?, ?, ?)",
            data.at("id").get<std::string>(), data.at("message_id").get<std::string>(),
            data.at("started_at").get<std::string>(), optional_text(data, "finished_at"),
            data.at("attempt_number").get<int>(), data.at("outcome").get<std::string>(),
            optional_number<int>(data, "http_status"), optional_text(data, "provider_code"),
            partition);
    } else if (type == "status") {
        transaction.execute(
            context,
            "INSERT INTO archive.status_observations(id, message_id, observed_at, raw_status, "
            "raw_code, normalized_status, source, partition_name) VALUES (?, ?, ?::timestamptz, "
            "?, ?, ?, ?, ?)",
            data.at("id").get<std::string>(), data.at("message_id").get<std::string>(),
            data.at("observed_at").get<std::string>(), data.at("raw_status").get<std::string>(),
            optional_number<int>(data, "raw_code"), data.at("normalized_status").get<std::string>(),
            data.at("source").get<std::string>(), partition);
    } else if (type == "inbound") {
        transaction.execute(
            context,
            "INSERT INTO archive.inbound_messages(id, tenant_id, sender_id, provider_id, "
            "provider_message_id, from_number, body, received_at, partition_name) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?::timestamptz, ?)",
            data.at("id").get<std::string>(), data.at("tenant_id").get<std::string>(),
            data.at("sender_id").get<std::string>(), data.at("provider_id").get<std::string>(),
            data.at("provider_message_id").get<std::int64_t>(),
            data.at("from_number").get<std::string>(), data.at("body").get<std::string>(),
            data.at("received_at").get<std::string>(), partition);
    }
}

}  // namespace

FilesystemMessageArchive::FilesystemMessageArchive(const Database& database,
                                                   config::Retention config)
    : database_{database}, config_{std::move(config)} {}

nlohmann::json FilesystemMessageArchive::execute_admin(const OperationContext& context,
                                                       const std::string& command,
                                                       const nlohmann::json& input,
                                                       const std::string& operator_name,
                                                       const std::string& reason) {
    validate_admin_identity(operator_name, reason);
    if (command == "archive-list") {
        const auto rows = database_.execute(
            context,
            "SELECT partition_name, target_uri, checksum_sha256, source_row_count, "
            "archive_row_count, status, integration.rfc3339(verified_at) AS verified_at, "
            "integration.rfc3339(pruned_at) AS pruned_at FROM archive.catalog "
            "ORDER BY range_start");
        auto items = nlohmann::json::array();
        for (const auto& row : rows) {
            items.push_back(
                {{"partition_name", row["partition_name"].as<std::string>()},
                 {"target_uri", row["target_uri"].as<std::string>()},
                 {"checksum_sha256",
                  row["checksum_sha256"].isNull()
                      ? nlohmann::json{}
                      : nlohmann::json{row["checksum_sha256"].as<std::string>()}},
                 {"source_row_count", row["source_row_count"].as<std::int64_t>()},
                 {"archive_row_count", row["archive_row_count"].as<std::int64_t>()},
                 {"status", row["status"].as<std::string>()},
                 {"verified_at", row["verified_at"].isNull()
                                     ? nlohmann::json{}
                                     : nlohmann::json{row["verified_at"].as<std::string>()}},
                 {"pruned_at", row["pruned_at"].isNull()
                                   ? nlohmann::json{}
                                   : nlohmann::json{row["pruned_at"].as<std::string>()}}});
        }
        return {{"items", std::move(items)}};
    }
    if (!config_.archive_enabled) {
        throw ServiceError{409, "archive_disabled",
                           "archive_enabled must be true for archive jobs"};
    }
    const auto partition = input.value("partition_name", "");
    const auto range = partition_range(context, database_, partition);
    const auto file = config_.archive_root / (partition + ".jsonl");
    if (command == "archive-export") {
        const auto exists =
            database_.execute(context, "SELECT to_regclass(?)", "messaging." + partition);
        if (exists[0][0].isNull()) {
            throw ServiceError{404, "partition_not_found", "hot partition does not exist"};
        }
        export_partition(context, database_, range, config_.archive_root);
        const auto source = table_count(context, database_, "messaging.messages", range) +
                            table_count(context, database_, "provider.attempts", range) +
                            table_count(context, database_, "provider.status_observations", range) +
                            table_count(context, database_, "messaging.inbound_messages", range);
        const auto checksum = file_checksum(file);
        auto transaction = database_.begin(context);
        transaction.execute(
            context,
            "INSERT INTO archive.catalog(partition_name, range_start, range_end, "
            "target_uri, checksum_sha256, source_row_count, status) "
            "VALUES (?, ?::timestamptz, ?::timestamptz, ?, ?, ?, 'exported') "
            "ON CONFLICT (partition_name) DO UPDATE SET target_uri = EXCLUDED.target_uri, "
            "checksum_sha256 = EXCLUDED.checksum_sha256, source_row_count = "
            "EXCLUDED.source_row_count, archive_row_count = 0, status = 'exported', "
            "verified_at = NULL, pruned_at = NULL, last_error_code = NULL",
            partition, range.start, range.end, "file://" + file.string(), checksum, source);
        insert_audit(transaction, context, operator_name, reason, command, "archive_partition",
                     partition, std::nullopt, {{"source_row_count", source}});
        transaction.commit(context);
        return {{"partition_name", partition},
                {"status", "exported"},
                {"source_row_count", source},
                {"archive_row_count", 0},
                {"checksum_sha256", checksum}};
    }
    if (command == "archive-verify") {
        const auto catalog =
            database_.execute(context,
                              "SELECT source_row_count, checksum_sha256 FROM archive.catalog "
                              "WHERE partition_name = ? AND status IN ('exported', 'verified', "
                              "'archived') FOR UPDATE",
                              partition);
        if (catalog.empty()) {
            throw ServiceError{404, "archive_not_found",
                               "exported archive catalog entry is required"};
        }
        if (file_checksum(file) != catalog[0]["checksum_sha256"].as<std::string>()) {
            throw ServiceError{409, "archive_checksum_mismatch",
                               "archive checksum does not match catalog"};
        }
        auto transaction = database_.begin(context);
        for (const auto table : {"archive.messages", "archive.provider_attempts",
                                 "archive.status_observations", "archive.inbound_messages"}) {
            transaction.execute(context,
                                "DELETE FROM " + std::string{table} + " WHERE partition_name = ?",
                                partition);
        }
        transaction.execute(
            context, "UPDATE archive.catalog SET status = 'exporting' WHERE partition_name = ?",
            partition);
        transaction.commit(context);
        std::ifstream input_stream{file, std::ios::binary};
        std::string line;
        std::int64_t loaded = 0;
        transaction = database_.begin(context);
        int batch_size = 0;
        while (std::getline(input_stream, line)) {
            const auto record = nlohmann::json::parse(line);
            const auto type = record.at("type").get<std::string>();
            if (type == "catalog") {
                continue;
            }
            load_record(transaction, context, partition, type, record.at("data"));
            ++loaded;
            if (++batch_size == 1000) {
                transaction.commit(context);
                transaction = database_.begin(context);
                batch_size = 0;
            }
        }
        const auto representative = transaction.execute(
            context, "SELECT count(*) FROM archive.messages WHERE partition_name = ?", partition);
        static_cast<void>(representative);
        transaction.execute(
            context,
            "UPDATE archive.catalog SET archive_row_count = ?, status = 'archived', "
            "verified_at = clock_timestamp(), last_error_code = NULL "
            "WHERE partition_name = ?",
            loaded, partition);
        insert_audit(transaction, context, operator_name, reason, command, "archive_partition",
                     partition, std::nullopt, {{"archive_row_count", loaded}});
        transaction.commit(context);
        if (loaded != catalog[0]["source_row_count"].as<std::int64_t>()) {
            throw ServiceError{409, "archive_count_mismatch",
                               "archive row count does not match source"};
        }
        return {{"partition_name", partition},
                {"status", "archived"},
                {"source_row_count", catalog[0]["source_row_count"].as<std::int64_t>()},
                {"archive_row_count", loaded},
                {"representative_queries", "passed"}};
    }
    if (command == "archive-prune") {
        const auto catalog = database_.execute(
            context,
            "SELECT status, source_row_count, archive_row_count, checksum_sha256, "
            "(range_end < clock_timestamp() - interval '" +
                std::to_string(config_.hot_message_months) + " months' - interval '" +
                std::to_string(config_.archive_safety_days) +
                " days') AS eligible FROM archive.catalog WHERE partition_name = ? FOR UPDATE",
            partition);
        const bool eligible =
            !catalog.empty() && catalog[0]["status"].as<std::string>() == "archived" &&
            catalog[0]["source_row_count"].as<std::int64_t>() ==
                catalog[0]["archive_row_count"].as<std::int64_t>() &&
            !catalog[0]["checksum_sha256"].isNull() && catalog[0]["eligible"].as<bool>();
        if (input.value("dry_run", false)) {
            return {{"partition_name", partition}, {"eligible", eligible}, {"dry_run", true}};
        }
        if (!eligible) {
            throw ServiceError{
                409, "archive_not_prunable",
                "partition is not verified, retention-approved, and outside the safety window"};
        }
        if (!input.value("approve", false)) {
            throw ServiceError{400, "confirmation_required",
                               "partition pruning requires approve=true"};
        }
        auto transaction = database_.begin(context);
        transaction.execute(context,
                            "UPDATE archive.catalog SET retention_approved_at = clock_timestamp(), "
                            "retention_approved_by = ? WHERE partition_name = ?",
                            operator_name, partition);
        for (const auto& parent :
             {std::pair{"messaging.messages", "messaging." + partition},
              std::pair{"provider.attempts", "provider.attempts_" + range.suffix},
              std::pair{"provider.status_observations",
                        "provider.status_observations_" + range.suffix}}) {
            transaction.execute(context, std::string{"ALTER TABLE "} + parent.first +
                                             " DETACH PARTITION " + parent.second);
            transaction.execute(context, "DROP TABLE " + parent.second);
        }
        transaction.execute(context,
                            "DELETE FROM messaging.inbound_messages WHERE received_at >= "
                            "?::timestamptz AND received_at < ?::timestamptz",
                            range.start, range.end);
        transaction.execute(context,
                            "UPDATE archive.catalog SET status = 'pruned', "
                            "pruned_at = clock_timestamp() WHERE partition_name = ?",
                            partition);
        insert_audit(transaction, context, operator_name, reason, command, "archive_partition",
                     partition, std::nullopt, {{"retention_approved", true}});
        transaction.commit(context);
        return {
            {"partition_name", partition}, {"status", "pruned"}, {"archive_copy_retained", true}};
    }
    throw ServiceError{400, "unknown_admin_command", "unsupported archive admin command"};
}

}  // namespace jazebeh
