#include "domain/money.hpp"

#include <stdexcept>

namespace jazebeh {

Toman checked_add(const Toman left, const Toman right) {
    Toman result{};
    if (__builtin_add_overflow(left, right, &result)) {
        throw std::overflow_error{"Toman addition overflow"};
    }
    return result;
}

Toman checked_subtract(const Toman left, const Toman right) {
    Toman result{};
    if (__builtin_sub_overflow(left, right, &result)) {
        throw std::overflow_error{"Toman subtraction overflow"};
    }
    return result;
}

Toman checked_multiply(const Toman left, const Toman right) {
    Toman result{};
    if (__builtin_mul_overflow(left, right, &result)) {
        throw std::overflow_error{"Toman multiplication overflow"};
    }
    return result;
}

Toman checked_negate(const Toman value) {
    Toman result{};
    if (__builtin_sub_overflow(Toman{0}, value, &result)) {
        throw std::overflow_error{"Toman negation overflow"};
    }
    return result;
}

}  // namespace jazebeh
