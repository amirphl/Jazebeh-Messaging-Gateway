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

constexpr std::int64_t archive_batch_size = 1000;
constexpr std::string_view zero_uuid = "00000000-0000-0000-0000-000000000000";

struct PartitionRange {
    std::string partition;
    std::string suffix;
    std::string start;
    std::string end;
};

struct ArchiveCounts {
    std::int64_t message{0};
    std::int64_t attempt{0};
    std::int64_t status{0};
    std::int64_t inbound{0};

    [[nodiscard]] std::int64_t total() const noexcept {
        return message + attempt + status + inbound;
    }
    bool operator==(const ArchiveCounts&) const = default;
};

nlohmann::json counts_json(const ArchiveCounts& counts) {
    return {{"message", counts.message},
            {"attempt", counts.attempt},
            {"status", counts.status},
            {"inbound", counts.inbound}};
}

ArchiveCounts counts_from_json(const nlohmann::json& value) {
    if (!value.is_object()) {
        throw ServiceError{409, "archive_export_required",
                           "archive per-table source counts are missing"};
    }
    try {
        return ArchiveCounts{.message = value.at("message").get<std::int64_t>(),
                             .attempt = value.at("attempt").get<std::int64_t>(),
                             .status = value.at("status").get<std::int64_t>(),
                             .inbound = value.at("inbound").get<std::int64_t>()};
    } catch (const std::exception&) {
        throw ServiceError{409, "archive_export_required",
                           "archive per-table source counts are invalid"};
    }
}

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

std::filesystem::path archive_file(const std::string& target_uri, const std::string& partition) {
    if (!target_uri.starts_with("file://")) {
        throw ServiceError{409, "archive_target_invalid", "archive target must use file://"};
    }
    const std::filesystem::path path = target_uri.substr(7);
    if (path.filename() != partition + ".jsonl") {
        throw ServiceError{409, "archive_target_invalid", "archive target filename is invalid"};
    }
    return path;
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
    if (!input.eof()) {
        throw ServiceError{503, "archive_read_failed", "archive file reading failed"};
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    if (EVP_DigestFinal_ex(context.get(), digest.data(), &size) != 1) {
        throw std::runtime_error{"cannot finalize checksum"};
    }
    return hex_encode(reinterpret_cast<std::byte*>(digest.data()), size);
}

class ArchiveLease {
   public:
    ArchiveLease(const Database& database, const OperationContext& context, std::string partition)
        : database_{database}, partition_{std::move(partition)}, owner_{generate_uuid()} {
        const auto acquired = database_.execute(
            context,
            "INSERT INTO archive.job_leases(partition_name, owner, expires_at) "
            "VALUES (?, ?, clock_timestamp() + interval '10 minutes') "
            "ON CONFLICT (partition_name) DO UPDATE SET owner = EXCLUDED.owner, "
            "expires_at = EXCLUDED.expires_at, updated_at = clock_timestamp() "
            "WHERE archive.job_leases.expires_at < clock_timestamp() RETURNING partition_name",
            partition_, owner_);
        if (acquired.empty()) {
            throw ServiceError{409, "archive_job_busy", "another archive job holds this partition"};
        }
    }

    ArchiveLease(const ArchiveLease&) = delete;
    ArchiveLease& operator=(const ArchiveLease&) = delete;

    ~ArchiveLease() {
        try {
            const auto context = OperationContext::create(std::chrono::seconds{2});
            static_cast<void>(database_.execute(
                context, "DELETE FROM archive.job_leases WHERE partition_name = ? AND owner = ?",
                partition_, owner_));
        } catch (const std::exception& error) {
            static_cast<void>(error);
        }
    }

    void renew(const OperationContext& context) {
        const auto renewed = database_.execute(
            context,
            "UPDATE archive.job_leases SET expires_at = clock_timestamp() + "
            "interval '10 minutes', updated_at = clock_timestamp() "
            "WHERE partition_name = ? AND owner = ? AND expires_at > clock_timestamp() "
            "RETURNING partition_name",
            partition_, owner_);
        if (renewed.empty()) {
            throw ServiceError{409, "archive_lease_lost", "archive job lease was lost"};
        }
    }

   private:
    const Database& database_;
    std::string partition_;
    std::string owner_;
};

std::int64_t table_count(SqlTransaction& transaction, const OperationContext& context,
                         const std::string& table, const std::string& time_column,
                         const PartitionRange& range) {
    const auto result =
        transaction.execute(context,
                            "SELECT count(*) FROM " + table + " WHERE " + time_column +
                                " >= ?::timestamptz AND " + time_column + " < ?::timestamptz",
                            range.start, range.end);
    return result[0][0].as<std::int64_t>();
}

ArchiveCounts source_counts(SqlTransaction& transaction, const OperationContext& context,
                            const PartitionRange& range) {
    return ArchiveCounts{
        .message = table_count(transaction, context, "messaging.messages", "accepted_at", range),
        .attempt = table_count(transaction, context, "provider.attempts", "started_at", range),
        .status =
            table_count(transaction, context, "provider.status_observations", "observed_at", range),
        .inbound =
            table_count(transaction, context, "messaging.inbound_messages", "received_at", range)};
}

ArchiveCounts loaded_counts(SqlTransaction& transaction, const OperationContext& context,
                            const std::string& partition) {
    ArchiveCounts counts;
    const auto tables = std::array<std::pair<std::string_view, std::int64_t ArchiveCounts::*>, 4>{
        std::pair{"archive.messages", &ArchiveCounts::message},
        std::pair{"archive.provider_attempts", &ArchiveCounts::attempt},
        std::pair{"archive.status_observations", &ArchiveCounts::status},
        std::pair{"archive.inbound_messages", &ArchiveCounts::inbound}};
    for (const auto& [table, member] : tables) {
        const auto result = transaction.execute(
            context, "SELECT count(*) FROM " + std::string{table} + " WHERE partition_name = ?",
            partition);
        counts.*member = result[0][0].as<std::int64_t>();
    }
    return counts;
}

void export_messages(SqlTransaction& transaction, const OperationContext& context,
                     const PartitionRange& range, std::ofstream& output, ArchiveCounts& exported,
                     ArchiveLease& lease) {
    std::string after_time;
    std::string after_id{zero_uuid};
    for (;;) {
        lease.renew(context);
        const auto rows = transaction.execute(
            context,
            "SELECT row_to_json(m)::text AS data, r.client_message_id FROM messaging.messages m "
            "JOIN messaging.message_registry r ON r.id = m.id "
            "WHERE m.accepted_at >= ?::timestamptz AND m.accepted_at < ?::timestamptz "
            "AND (? = '' OR (m.accepted_at, m.id) > "
            "(NULLIF(?, '')::timestamptz, ?::uuid)) "
            "ORDER BY m.accepted_at, m.id LIMIT 1000",
            range.start, range.end, after_time, after_time, after_id);
        for (const auto& row : rows) {
            auto data = nlohmann::json::parse(row["data"].as<std::string>());
            data["client_message_id"] = row["client_message_id"].as<std::string>();
            after_time = data.at("accepted_at").get<std::string>();
            after_id = data.at("id").get<std::string>();
            output << nlohmann::json{{"type", "message"}, {"data", std::move(data)}}.dump() << '\n';
            ++exported.message;
        }
        if (rows.size() < archive_batch_size) {
            return;
        }
    }
}

void export_table(SqlTransaction& transaction, const OperationContext& context,
                  const PartitionRange& range, const std::string& type, const std::string& table,
                  const std::string& time_column, std::int64_t ArchiveCounts::* member,
                  std::ofstream& output, ArchiveCounts& exported, ArchiveLease& lease) {
    std::string after_time;
    std::string after_id{zero_uuid};
    std::string sql = "SELECT row_to_json(m)::text AS data FROM ";
    sql += table;
    sql += " m WHERE m.";
    sql += time_column;
    sql += " >= ?::timestamptz AND m.";
    sql += time_column;
    sql += " < ?::timestamptz AND (? = '' OR (m.";
    sql += time_column;
    sql += ", m.id) > (NULLIF(?, '')::timestamptz, ?::uuid)) ORDER BY m.";
    sql += time_column;
    sql += ", m.id LIMIT 1000";
    for (;;) {
        lease.renew(context);
        const auto rows = transaction.execute(context, sql, range.start, range.end, after_time,
                                              after_time, after_id);
        for (const auto& row : rows) {
            const auto data = nlohmann::json::parse(row["data"].as<std::string>());
            after_time = data.at(time_column).get<std::string>();
            after_id = data.at("id").get<std::string>();
            output << nlohmann::json{{"type", type}, {"data", data}}.dump() << '\n';
            ++(exported.*member);
        }
        if (rows.size() < archive_batch_size) {
            return;
        }
    }
}

ArchiveCounts export_partition(const OperationContext& context, const Database& database,
                               const PartitionRange& range, const std::filesystem::path& file,
                               ArchiveLease& lease) {
    std::filesystem::create_directories(file.parent_path());
    const auto temporary = file.parent_path() / (file.filename().string() + ".tmp");
    auto transaction = database.begin(context);
    transaction.execute(context, "SET TRANSACTION ISOLATION LEVEL REPEATABLE READ READ ONLY");
    const auto expected = source_counts(transaction, context, range);
    ArchiveCounts exported;
    try {
        std::ofstream output{temporary, std::ios::binary | std::ios::trunc};
        if (!output) {
            throw ServiceError{503, "archive_write_failed",
                               "archive temporary file cannot be written"};
        }
        output << nlohmann::json{{"type", "catalog"},
                                 {"format_version", 1},
                                 {"partition", range.partition}}
                      .dump()
               << '\n';
        export_messages(transaction, context, range, output, exported, lease);
        export_table(transaction, context, range, "attempt", "provider.attempts", "started_at",
                     &ArchiveCounts::attempt, output, exported, lease);
        export_table(transaction, context, range, "status", "provider.status_observations",
                     "observed_at", &ArchiveCounts::status, output, exported, lease);
        export_table(transaction, context, range, "inbound", "messaging.inbound_messages",
                     "received_at", &ArchiveCounts::inbound, output, exported, lease);
        if (exported != expected) {
            throw ServiceError{409, "archive_source_changed",
                               "archive source counts changed during export"};
        }
        output << nlohmann::json{{"type", "complete"}, {"counts", counts_json(exported)}}.dump()
               << '\n';
        output.flush();
        if (!output) {
            throw ServiceError{503, "archive_write_failed", "archive file flush failed"};
        }
        output.close();
        transaction.commit(context);
        std::filesystem::rename(temporary, file);
        return exported;
    } catch (...) {
        transaction.rollback();
        std::error_code ignored;
        std::filesystem::remove(temporary, ignored);
        throw;
    }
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
            "verification_state, financial_state, provider_id, provider_message_id, "
            "reserved_toman, charged_toman, refunded_toman, delivered_at, provider_customer_id, "
            "terminal_status_at, partition_name) "
            "VALUES (?, ?, ?::timestamptz, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, "
            "?::timestamptz, ?, ?::timestamptz, ?)",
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
            data.at("refunded_toman").get<Toman>(), optional_text(data, "delivered_at"),
            optional_number<std::int64_t>(data, "provider_customer_id"),
            optional_text(data, "terminal_status_at"), partition);
    } else if (type == "attempt") {
        transaction.execute(
            context,
            "INSERT INTO archive.provider_attempts(id, message_id, started_at, finished_at, "
            "attempt_number, outcome, http_status, provider_code, safe_detail, partition_name) "
            "VALUES (?, ?, ?::timestamptz, ?::timestamptz, ?, ?, ?, ?, ?, ?)",
            data.at("id").get<std::string>(), data.at("message_id").get<std::string>(),
            data.at("started_at").get<std::string>(), optional_text(data, "finished_at"),
            data.at("attempt_number").get<int>(), data.at("outcome").get<std::string>(),
            optional_number<int>(data, "http_status"), optional_text(data, "provider_code"),
            optional_text(data, "safe_detail"), partition);
    } else if (type == "status") {
        transaction.execute(
            context,
            "INSERT INTO archive.status_observations(id, message_id, observed_at, raw_status, "
            "raw_code, normalized_status, source, provider_observed_at, partition_name) "
            "VALUES (?, ?, ?::timestamptz, ?, ?, ?, ?, ?::timestamptz, ?)",
            data.at("id").get<std::string>(), data.at("message_id").get<std::string>(),
            data.at("observed_at").get<std::string>(), data.at("raw_status").get<std::string>(),
            optional_number<int>(data, "raw_code"), data.at("normalized_status").get<std::string>(),
            data.at("source").get<std::string>(), optional_text(data, "provider_observed_at"),
            partition);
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
    } else {
        throw ServiceError{409, "archive_format_invalid", "archive record type is invalid"};
    }
}

nlohmann::json representative_queries(SqlTransaction& transaction, const OperationContext& context,
                                      const PartitionRange& range) {
    auto result = nlohmann::json{{"message_rows", 0}, {"summary_buckets", 0}, {"inbound_rows", 0}};
    const auto tenant = transaction.execute(context,
                                            "SELECT tenant_id FROM archive.messages WHERE "
                                            "partition_name = ? ORDER BY tenant_id LIMIT 1",
                                            range.partition);
    if (!tenant.empty()) {
        const auto tenant_id = tenant[0]["tenant_id"].as<std::string>();
        const auto messages = transaction.execute(
            context,
            "SELECT a.id, integration.rfc3339(a.accepted_at) AS created_at, "
            "coalesce(-settlement.reserved_delta_toman, 0) AS charged_toman, "
            "coalesce(-refund.reserved_delta_toman, 0) AS refunded_toman "
            "FROM archive.messages a JOIN archive.catalog c ON c.partition_name = a.partition_name "
            "LEFT JOIN finance.journals settlement ON settlement.message_id = a.id "
            "AND settlement.operation = 'settlement' "
            "LEFT JOIN finance.journals refund ON refund.message_id = a.id "
            "AND refund.operation = 'refund' "
            "WHERE c.status IN ('verified', 'archived', 'pruned') AND a.partition_name = ? "
            "AND a.tenant_id = ? AND a.accepted_at >= ?::timestamptz "
            "AND a.accepted_at < ?::timestamptz "
            "ORDER BY a.accepted_at DESC, a.id DESC LIMIT 2",
            range.partition, tenant_id, range.start, range.end);
        if (messages.empty()) {
            throw ServiceError{409, "archive_query_failed",
                               "representative message report returned no rows"};
        }
        result["message_rows"] = messages.size();
        const auto summary = transaction.execute(
            context,
            "SELECT date_trunc('day', a.accepted_at) AS bucket, count(*) AS total, "
            "coalesce(sum(-settlement.reserved_delta_toman), 0) AS charged, "
            "coalesce(sum(-refund.reserved_delta_toman), 0) AS refunded "
            "FROM archive.messages a JOIN archive.catalog c ON c.partition_name = a.partition_name "
            "LEFT JOIN finance.journals settlement ON settlement.message_id = a.id "
            "AND settlement.operation = 'settlement' "
            "LEFT JOIN finance.journals refund ON refund.message_id = a.id "
            "AND refund.operation = 'refund' "
            "WHERE c.status IN ('verified', 'archived', 'pruned') AND a.partition_name = ? "
            "AND a.tenant_id = ? AND a.accepted_at >= ?::timestamptz "
            "AND a.accepted_at < ?::timestamptz GROUP BY bucket ORDER BY bucket",
            range.partition, tenant_id, range.start, range.end);
        if (summary.empty()) {
            throw ServiceError{409, "archive_query_failed",
                               "representative summary report returned no rows"};
        }
        result["summary_buckets"] = summary.size();
    }
    const auto inbound = transaction.execute(
        context,
        "SELECT a.id FROM archive.inbound_messages a "
        "JOIN archive.catalog c ON c.partition_name = a.partition_name "
        "WHERE c.status IN ('verified', 'archived', 'pruned') AND a.partition_name = ? "
        "AND a.received_at >= ?::timestamptz AND a.received_at < ?::timestamptz LIMIT 1",
        range.partition, range.start, range.end);
    result["inbound_rows"] = inbound.size();
    return result;
}

void update_load_failure(const Database& database, const OperationContext& context,
                         const std::string& partition, const ArchiveCounts& loaded,
                         const std::string& code) {
    auto failure = database.begin(context);
    failure.execute(context,
                    "UPDATE archive.catalog SET status = 'exported', archive_row_count = ?, "
                    "archive_counts = ?::jsonb, verified_at = NULL, last_error_code = ? "
                    "WHERE partition_name = ?",
                    loaded.total(), counts_json(loaded).dump(), code, partition);
    failure.commit(context);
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
            "archive_row_count, source_counts, archive_counts, representative_queries, status, "
            "integration.rfc3339(verified_at) AS verified_at, integration.rfc3339(pruned_at) "
            "AS pruned_at, last_error_code FROM archive.catalog ORDER BY range_start");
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
                 {"source_counts", nlohmann::json::parse(row["source_counts"].as<std::string>())},
                 {"archive_counts", nlohmann::json::parse(row["archive_counts"].as<std::string>())},
                 {"representative_queries",
                  nlohmann::json::parse(row["representative_queries"].as<std::string>())},
                 {"status", row["status"].as<std::string>()},
                 {"verified_at", row["verified_at"].isNull()
                                     ? nlohmann::json{}
                                     : nlohmann::json{row["verified_at"].as<std::string>()}},
                 {"pruned_at", row["pruned_at"].isNull()
                                   ? nlohmann::json{}
                                   : nlohmann::json{row["pruned_at"].as<std::string>()}},
                 {"last_error_code",
                  row["last_error_code"].isNull()
                      ? nlohmann::json{}
                      : nlohmann::json{row["last_error_code"].as<std::string>()}}});
        }
        return {{"items", std::move(items)}};
    }
    if (!config_.archive_enabled) {
        throw ServiceError{409, "archive_disabled",
                           "archive_enabled must be true for archive jobs"};
    }
    const auto partition = input.value("partition_name", "");
    const auto range = partition_range(context, database_, partition);
    const auto default_file = config_.archive_root / (partition + ".jsonl");

    if (command == "archive-export") {
        const auto existing = database_.execute(
            context,
            "SELECT status, target_uri, checksum_sha256, source_row_count, archive_row_count "
            "FROM archive.catalog WHERE partition_name = ?",
            partition);
        if (!existing.empty()) {
            const auto status = existing[0]["status"].as<std::string>();
            if (status == "archived" || status == "pruned") {
                const auto file =
                    archive_file(existing[0]["target_uri"].as<std::string>(), partition);
                if (file_checksum(file) != existing[0]["checksum_sha256"].as<std::string>()) {
                    throw ServiceError{409, "archive_checksum_mismatch",
                                       "archive checksum does not match catalog"};
                }
                return {{"partition_name", partition},
                        {"status", status},
                        {"source_row_count", existing[0]["source_row_count"].as<std::int64_t>()},
                        {"archive_row_count", existing[0]["archive_row_count"].as<std::int64_t>()},
                        {"idempotent_replay", true}};
            }
        } else {
            auto transaction = database_.begin(context);
            transaction.execute(
                context,
                "INSERT INTO archive.catalog(partition_name, range_start, range_end, target_uri, "
                "status) VALUES (?, ?::timestamptz, ?::timestamptz, ?, 'exporting')",
                partition, range.start, range.end, "file://" + default_file.string());
            transaction.commit(context);
        }
        ArchiveLease lease{database_, context, partition};
        const auto exists =
            database_.execute(context, "SELECT to_regclass(?)", "messaging." + partition);
        if (exists[0][0].isNull()) {
            throw ServiceError{404, "partition_not_found", "hot partition does not exist"};
        }
        const auto source = export_partition(context, database_, range, default_file, lease);
        const auto checksum = file_checksum(default_file);
        auto transaction = database_.begin(context);
        transaction.execute(
            context,
            "UPDATE archive.catalog SET target_uri = ?, checksum_sha256 = ?, "
            "source_row_count = ?, source_counts = ?::jsonb, archive_row_count = 0, "
            "archive_counts = '{}'::jsonb, representative_queries = '{}'::jsonb, "
            "status = 'exported', verified_at = NULL, pruned_at = NULL, last_error_code = NULL "
            "WHERE partition_name = ?",
            "file://" + default_file.string(), checksum, source.total(), counts_json(source).dump(),
            partition);
        insert_audit(transaction, context, operator_name, reason, command, "archive_partition",
                     partition, std::nullopt, {{"source_row_count", source.total()}});
        transaction.commit(context);
        return {{"partition_name", partition},
                {"status", "exported"},
                {"source_row_count", source.total()},
                {"source_counts", counts_json(source)},
                {"archive_row_count", 0},
                {"checksum_sha256", checksum}};
    }

    const auto catalog = database_.execute(
        context,
        "SELECT status, target_uri, source_row_count, archive_row_count, source_counts, "
        "checksum_sha256, (range_end < clock_timestamp() - interval '" +
            std::to_string(config_.hot_message_months) + " months' - interval '" +
            std::to_string(config_.archive_safety_days) +
            " days') AS eligible FROM archive.catalog WHERE partition_name = ?",
        partition);
    if (catalog.empty()) {
        throw ServiceError{404, "archive_not_found", "archive catalog entry is required"};
    }
    const auto file = archive_file(catalog[0]["target_uri"].as<std::string>(), partition);
    const auto status = catalog[0]["status"].as<std::string>();
    const auto source =
        counts_from_json(nlohmann::json::parse(catalog[0]["source_counts"].as<std::string>()));
    if (source.total() != catalog[0]["source_row_count"].as<std::int64_t>()) {
        throw ServiceError{409, "archive_count_mismatch", "catalog source counts are inconsistent"};
    }
    if (file_checksum(file) != catalog[0]["checksum_sha256"].as<std::string>()) {
        throw ServiceError{409, "archive_checksum_mismatch",
                           "archive checksum does not match catalog"};
    }

    if (command == "archive-verify") {
        if (status != "exported" && status != "exporting" && status != "verified" &&
            status != "archived" && status != "pruned") {
            throw ServiceError{409, "archive_not_verifiable", "archive cannot be verified"};
        }
        ArchiveLease lease{database_, context, partition};
        if (status == "archived" || status == "pruned") {
            auto transaction = database_.begin(context);
            if (loaded_counts(transaction, context, partition) != source) {
                throw ServiceError{409, "archive_count_mismatch",
                                   "loaded archive counts do not match source"};
            }
            const auto representative = representative_queries(transaction, context, range);
            transaction.execute(context,
                                "UPDATE archive.catalog SET representative_queries = ?::jsonb, "
                                "last_error_code = NULL WHERE partition_name = ?",
                                representative.dump(), partition);
            insert_audit(transaction, context, operator_name, reason, command, "archive_partition",
                         partition, std::nullopt, {{"idempotent_replay", true}});
            transaction.commit(context);
            return {{"partition_name", partition},
                    {"status", status},
                    {"source_row_count", source.total()},
                    {"archive_row_count", source.total()},
                    {"representative_queries", representative},
                    {"idempotent_replay", true}};
        }

        ArchiveCounts loaded;
        if (status != "verified") {
            auto reset = database_.begin(context);
            for (const auto* const table :
                 {"archive.messages", "archive.provider_attempts", "archive.status_observations",
                  "archive.inbound_messages"}) {
                reset.execute(context,
                              "DELETE FROM " + std::string{table} + " WHERE partition_name = ?",
                              partition);
            }
            reset.execute(context,
                          "UPDATE archive.catalog SET status = 'exporting', archive_row_count = 0, "
                          "archive_counts = '{}'::jsonb, representative_queries = '{}'::jsonb, "
                          "verified_at = NULL, last_error_code = NULL WHERE partition_name = ?",
                          partition);
            reset.commit(context);

            try {
                std::ifstream input_stream{file, std::ios::binary};
                if (!input_stream) {
                    throw ServiceError{503, "archive_read_failed", "archive file cannot be read"};
                }
                std::string line;
                if (!std::getline(input_stream, line)) {
                    throw ServiceError{409, "archive_format_invalid", "archive file is empty"};
                }
                const auto header = nlohmann::json::parse(line);
                if (header.at("type") != "catalog" || header.at("format_version") != 1 ||
                    header.at("partition") != partition) {
                    throw ServiceError{409, "archive_format_invalid",
                                       "archive header does not match partition"};
                }
                auto transaction = database_.begin(context);
                std::int64_t batch = 0;
                bool complete = false;
                while (std::getline(input_stream, line)) {
                    lease.renew(context);
                    const auto record = nlohmann::json::parse(line);
                    const auto type = record.at("type").get<std::string>();
                    if (type == "complete") {
                        if (counts_from_json(record.at("counts")) != source) {
                            throw ServiceError{409, "archive_count_mismatch",
                                               "archive trailer counts do not match source"};
                        }
                        complete = true;
                        if (std::getline(input_stream, line)) {
                            throw ServiceError{409, "archive_format_invalid",
                                               "archive trailer must be the final record"};
                        }
                        break;
                    }
                    load_record(transaction, context, partition, type, record.at("data"));
                    if (type == "message") {
                        ++loaded.message;
                    } else if (type == "attempt") {
                        ++loaded.attempt;
                    } else if (type == "status") {
                        ++loaded.status;
                    } else if (type == "inbound") {
                        ++loaded.inbound;
                    }
                    if (++batch == archive_batch_size) {
                        transaction.execute(context,
                                            "UPDATE archive.catalog SET archive_row_count = ?, "
                                            "archive_counts = ?::jsonb WHERE partition_name = ?",
                                            loaded.total(), counts_json(loaded).dump(), partition);
                        transaction.commit(context);
                        transaction = database_.begin(context);
                        batch = 0;
                    }
                }
                if (!complete || loaded != source ||
                    loaded_counts(transaction, context, partition) != source) {
                    throw ServiceError{409, "archive_count_mismatch",
                                       "loaded archive counts do not match source"};
                }
                transaction.execute(context,
                                    "UPDATE archive.catalog SET archive_row_count = ?, "
                                    "archive_counts = ?::jsonb, status = 'verified' "
                                    "WHERE partition_name = ?",
                                    loaded.total(), counts_json(loaded).dump(), partition);
                transaction.commit(context);
            } catch (...) {
                update_load_failure(database_, context, partition, loaded, "archive_load_failed");
                throw;
            }
        }

        auto transaction = database_.begin(context);
        const auto representative = representative_queries(transaction, context, range);
        transaction.execute(context,
                            "UPDATE archive.catalog SET archive_row_count = ?, "
                            "archive_counts = ?::jsonb, representative_queries = ?::jsonb, "
                            "status = 'archived', verified_at = clock_timestamp(), "
                            "last_error_code = NULL WHERE partition_name = ?",
                            source.total(), counts_json(source).dump(), representative.dump(),
                            partition);
        insert_audit(transaction, context, operator_name, reason, command, "archive_partition",
                     partition, std::nullopt, {{"archive_row_count", source.total()}});
        transaction.commit(context);
        return {{"partition_name", partition},
                {"status", "archived"},
                {"source_row_count", source.total()},
                {"archive_row_count", source.total()},
                {"representative_queries", representative}};
    }

    if (command == "archive-prune") {
        const bool eligible =
            status == "archived" &&
            source.total() == catalog[0]["archive_row_count"].as<std::int64_t>() &&
            catalog[0]["eligible"].as<bool>();
        if (input.value("dry_run", false)) {
            return {{"partition_name", partition},
                    {"eligible", eligible},
                    {"archive_readable", true},
                    {"dry_run", true}};
        }
        if (status == "pruned") {
            return {{"partition_name", partition},
                    {"status", "pruned"},
                    {"archive_copy_retained", true},
                    {"idempotent_replay", true}};
        }
        if (!eligible) {
            throw ServiceError{409, "archive_not_prunable",
                               "partition is not verified and outside the safety window"};
        }
        if (!input.value("approve", false)) {
            throw ServiceError{400, "confirmation_required",
                               "partition pruning requires approve=true"};
        }
        ArchiveLease lease{database_, context, partition};
        {
            auto verification = database_.begin(context);
            if (loaded_counts(verification, context, partition) != source) {
                throw ServiceError{409, "archive_count_mismatch",
                                   "loaded archive counts do not match source"};
            }
            static_cast<void>(representative_queries(verification, context, range));
            verification.commit(context);
        }

        auto transaction = database_.begin(context);
        transaction.execute(
            context,
            "LOCK TABLE messaging.messages, provider.attempts, provider.status_observations, "
            "messaging.inbound_messages IN SHARE ROW EXCLUSIVE MODE");
        if (source_counts(transaction, context, range) != source) {
            throw ServiceError{409, "archive_source_changed",
                               "hot partition counts changed after archive verification"};
        }
        transaction.execute(context,
                            "UPDATE archive.catalog SET retention_approved_at = clock_timestamp(), "
                            "retention_approved_by = ? WHERE partition_name = ? AND status = "
                            "'archived' AND archive_row_count = source_row_count",
                            operator_name, partition);
        for (const auto& parent :
             {std::pair{"provider.attempts", "provider.attempts_" + range.suffix},
              std::pair{"provider.status_observations",
                        "provider.status_observations_" + range.suffix},
              std::pair{"messaging.messages", "messaging." + partition}}) {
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
                            "pruned_at = clock_timestamp(), last_error_code = NULL "
                            "WHERE partition_name = ?",
                            partition);
        insert_audit(transaction, context, operator_name, reason, command, "archive_partition",
                     partition, std::nullopt,
                     {{"retention_approved", true}, {"source_row_count", source.total()}});
        transaction.commit(context);
        return {
            {"partition_name", partition}, {"status", "pruned"}, {"archive_copy_retained", true}};
    }
    throw ServiceError{400, "unknown_admin_command", "unsupported archive admin command"};
}

}  // namespace jazebeh
