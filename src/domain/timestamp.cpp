#include "domain/timestamp.hpp"

#include <chrono>
#include <regex>

namespace jazebeh {

bool valid_rfc3339(const std::string& value) {
    if (value.empty()) {
        return true;
    }
    static const std::regex pattern{
        R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}[Tt][0-9]{2}:[0-9]{2}:[0-9]{2}(\.[0-9]+)?([Zz]|[+-][0-9]{2}:[0-9]{2})$)"};
    if (!std::regex_match(value, pattern)) {
        return false;
    }
    const auto number = [&value](const std::size_t offset, const std::size_t count) {
        return std::stoi(value.substr(offset, count));
    };
    const std::chrono::year_month_day date{
        std::chrono::year{number(0, 4)},
        std::chrono::month{static_cast<unsigned int>(number(5, 2))},
        std::chrono::day{static_cast<unsigned int>(number(8, 2))}};
    if (!date.ok() || number(11, 2) > 23 || number(14, 2) > 59 || number(17, 2) > 59) {
        return false;
    }
    const auto zone = value.find_last_of("+-");
    return zone == std::string::npos || zone < 19 ||
           (number(zone + 1, 2) <= 23 && number(zone + 4, 2) <= 59);
}

}  // namespace jazebeh
