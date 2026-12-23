#pragma once

#include <cmath>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <variant>

namespace pineforge {

enum class QuantityIntentKind { Units, Fraction, All };

// A requested amount, before executable quantity is rounded, reserved or
// reduced. A fraction retains its numerator and denominator so a frontend can
// preserve the caller's exact representation (for example 50 / 100).
class QuantityIntent {
    struct Units { double amount; };
    struct Fraction { double numerator; double denominator; };
    struct All {};
    struct AtLeastOneStep : Fraction {};
    struct Counted : Units { std::int64_t steps; };
    using Value = std::variant<Units, Fraction, All, AtLeastOneStep, Counted>;
public:
    using Kind = QuantityIntentKind;
    static QuantityIntent units(double amount) { return QuantityIntent(Units{amount}); }
    // Units whose whole steps are known. They keep the count, so nobody divides again.
    static QuantityIntent counted(std::int64_t steps, double units) {
        return QuantityIntent(Counted{{units}, steps});
    }
    static QuantityIntent fraction(double numerator, double denominator) {
        if (!std::isfinite(denominator) || denominator <= 0.0)
            throw std::invalid_argument("quantity fraction requires a positive finite denominator");
        return QuantityIntent(Fraction{numerator, denominator});
    }
    static QuantityIntent all() { return QuantityIntent(All{}); }
    // The same fraction, but one whole step where it comes to less. Without this
    // less than one step is nothing.
    QuantityIntent at_least_one_step() const { return QuantityIntent(AtLeastOneStep{share()}); }
    bool least_is_one_step() const { return std::holds_alternative<AtLeastOneStep>(value_); }
    std::optional<std::int64_t> steps() const {
        const auto* known = std::get_if<Counted>(&value_);
        return known ? std::optional(known->steps) : std::nullopt;
    }
    Kind kind() const {
        if (steps()) return Kind::Units;
        return least_is_one_step() ? Kind::Fraction : static_cast<Kind>(value_.index());
    }
    double units() const {
        const auto* known = std::get_if<Counted>(&value_);
        return known ? known->amount : std::get<Units>(value_).amount;
    }
    double numerator() const { return share().numerator; }
    double denominator() const { return share().denominator; }
private:
    explicit QuantityIntent(Value value) : value_(value) {}
    const Fraction& share() const {
        const auto* least = std::get_if<AtLeastOneStep>(&value_);
        return least ? *least : std::get<Fraction>(value_);
    }
    Value value_;
};

} // namespace pineforge
