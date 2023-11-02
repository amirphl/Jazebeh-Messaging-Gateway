#pragma once

#include <cstdint>

namespace jazebeh {

using Toman = std::int64_t;

[[nodiscard]] Toman checked_add(Toman left, Toman right);
[[nodiscard]] Toman checked_subtract(Toman left, Toman right);
[[nodiscard]] Toman checked_multiply(Toman left, Toman right);
[[nodiscard]] Toman checked_negate(Toman value);

}  // namespace jazebeh
