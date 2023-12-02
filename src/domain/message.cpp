#include "domain/message.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <stdexcept>

#include "application/service_error.hpp"

namespace jazebeh {
namespace {

std::uint32_t decode_code_point(const std::string_view body, std::size_t& index) {
    const auto first = static_cast<unsigned char>(body[index++]);
    if (first < 0x80U) {
        return first;
    }
    int continuation_count = 0;
    std::uint32_t code_point = 0;
    std::uint32_t minimum = 0;
    if ((first & 0xe0U) == 0xc0U) {
        continuation_count = 1;
        code_point = first & 0x1fU;
        minimum = 0x80;
    } else if ((first & 0xf0U) == 0xe0U) {
        continuation_count = 2;
        code_point = first & 0x0fU;
        minimum = 0x800;
    } else if ((first & 0xf8U) == 0xf0U) {
        continuation_count = 3;
        code_point = first & 0x07U;
        minimum = 0x10000;
    } else {
        throw ServiceError{422, "invalid_body_encoding", "message body must be valid UTF-8"};
    }
    if (index + static_cast<std::size_t>(continuation_count) > body.size()) {
        throw ServiceError{422, "invalid_body_encoding", "message body must be valid UTF-8"};
    }
    for (int offset = 0; offset < continuation_count; ++offset) {
        const auto next = static_cast<unsigned char>(body[index++]);
        if ((next & 0xc0U) != 0x80U) {
            throw ServiceError{422, "invalid_body_encoding", "message body must be valid UTF-8"};
        }
        code_point = (code_point << 6U) | (next & 0x3fU);
    }
    if (code_point < minimum || code_point > 0x10ffffU ||
        (code_point >= 0xd800U && code_point <= 0xdfffU)) {
        throw ServiceError{422, "invalid_body_encoding", "message body must be valid UTF-8"};
    }
    return code_point;
}

std::string uppercase_trimmed(std::string_view value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front())) != 0) {
        value.remove_prefix(1);
    }
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back())) != 0) {
        value.remove_suffix(1);
    }
    std::string result{value};
    std::ranges::transform(result, result.begin(), [](const unsigned char character) {
        return static_cast<char>(std::toupper(character));
    });
    return result;
}

}  // namespace

std::string normalize_iranian_recipient(std::string_view recipient) {
    if (recipient.starts_with('+')) {
        recipient.remove_prefix(1);
    }
    if (recipient.size() != 12 || !recipient.starts_with("989") ||
        !std::ranges::all_of(recipient, [](const unsigned char character) {
            return std::isdigit(character) != 0;
        })) {
        throw ServiceError{422, "invalid_recipient",
                           "recipient must be an Iranian mobile number in 98 format"};
    }
    return std::string{recipient};
}

BodyAnalysis analyze_sms_body(const std::string_view body) {
    if (body.empty() || body.size() > 3600) {
        throw ServiceError{422, "invalid_body_size",
                           "message body exceeds the byte limit or is empty"};
    }
    constexpr std::u32string_view gsm_basic =
        U"@£$¥èéùìòÇ\nØø\rÅåΔ_ΦΓΛΩΠΨΣΘΞÆæßÉ !\"#¤%&'()*+,-./"
        U"0123456789:;<=>?¡ABCDEFGHIJKLMNOPQRSTUVWXYZÄÖÑÜ§¿"
        U"abcdefghijklmnopqrstuvwxyzäöñüà\f";
    constexpr std::u32string_view gsm_extended = U"^{}\\[~]|€";
    bool gsm = true;
    int characters = 0;
    int gsm_units = 0;
    for (std::size_t index = 0; index < body.size();) {
        const auto code_point = decode_code_point(body, index);
        ++characters;
        if (characters > 900) {
            throw ServiceError{422, "invalid_body_size", "message body exceeds 900 characters"};
        }
        if (code_point == 0 ||
            (code_point < 0x20U && code_point != '\n' && code_point != '\r' && code_point != '\t' &&
             code_point != '\f') ||
            code_point > 0xffffU || (code_point >= 0x1f000U && code_point <= 0x1faffU) ||
            (code_point >= 0x2600U && code_point <= 0x27bfU)) {
            throw ServiceError{422, "unsupported_body_character",
                               "message body contains an unsupported control or emoji character"};
        }
        if (gsm_basic.contains(static_cast<char32_t>(code_point))) {
            ++gsm_units;
        } else if (gsm_extended.contains(static_cast<char32_t>(code_point))) {
            gsm_units += 2;
        } else {
            gsm = false;
        }
    }
    if (gsm) {
        const auto units = gsm_units <= 160 ? 160 : 153;
        return BodyAnalysis{.encoding = "gsm7",
                            .character_count = characters,
                            .byte_count = static_cast<int>(body.size()),
                            .segment_count = (gsm_units + units - 1) / units};
    }
    const auto units = characters <= 70 ? 70 : 67;
    return BodyAnalysis{.encoding = "ucs2",
                        .character_count = characters,
                        .byte_count = static_cast<int>(body.size()),
                        .segment_count = (characters + units - 1) / units};
}

int candoo_message_type(const std::string_view message_type) {
    static constexpr std::array<std::string_view, 6> types{
        "standard", "otp", "transactional", "commitment", "informational", "advertising"};
    const auto* const found = std::ranges::find(types, message_type);
    if (found == types.end()) {
        throw ServiceError{422, "invalid_message_type", "unsupported message type"};
    }
    return static_cast<int>(std::distance(types.begin(), found));
}

bool known_message_type(const std::string_view message_type) {
    try {
        static_cast<void>(candoo_message_type(message_type));
        return true;
    } catch (const ServiceError&) {
        return false;
    }
}

std::optional<std::string> normalize_provider_status(const std::string_view raw_status,
                                                     const int raw_code) {
    const auto status = uppercase_trimmed(raw_status);
    std::optional<std::string> from_status;
    if (status == "DELIVERED") {
        from_status = "delivered";
    } else if (status == "FAILED") {
        from_status = "failed";
    } else if (status == "BLACKLISTED") {
        from_status = "blacklisted";
    } else if (status == "REJECTED") {
        from_status = "provider_rejected";
    } else if (status == "PENDING" || status == "ENQUEUED" || status == "NOT FOUND") {
        from_status = "delivery_pending";
    }
    std::optional<std::string> from_code;
    switch (raw_code) {
        case 1:
            from_code = "delivered";
            break;
        case 3:
            from_code = "failed";
            break;
        case 4:
            from_code = "blacklisted";
            break;
        case 7:
            from_code = "provider_rejected";
            break;
        case -1:
        case 0:
        case 2:
            from_code = "delivery_pending";
            break;
        default:
            break;
    }
    if (from_status && from_code && from_status != from_code) {
        return std::nullopt;
    }
    return from_code ? from_code : from_status;
}

bool refundable_terminal_status(const std::string_view normalized_status) {
    return normalized_status == "failed" || normalized_status == "blacklisted" ||
           normalized_status == "provider_rejected";
}

}  // namespace jazebeh
