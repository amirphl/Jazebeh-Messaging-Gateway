#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace jazebeh {

struct BodyAnalysis {
    std::string encoding;
    int character_count{0};
    int byte_count{0};
    int segment_count{0};
};

[[nodiscard]] std::string normalize_iranian_recipient(std::string_view recipient);
[[nodiscard]] BodyAnalysis analyze_sms_body(std::string_view body);
[[nodiscard]] int candoo_message_type(std::string_view message_type);
[[nodiscard]] std::optional<std::string> normalize_provider_status(std::string_view raw_status,
                                                                   int raw_code);
[[nodiscard]] bool refundable_terminal_status(std::string_view normalized_status);
[[nodiscard]] bool known_message_type(std::string_view message_type);

}  // namespace jazebeh
