#pragma once

#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <array>
#include <cfenv>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <variant>

namespace pineforge {
enum class CommissionType { PERCENT = 0, CASH_PER_ORDER = 1, CASH_PER_CONTRACT = 2 };
}

namespace pineforge::order_action {

// A borrowed counter for one thread. No order or book owns a sample.
struct TradeWork {
    std::uint64_t quotients = 0, replacements = 0, label_walks = 0, texts = 0;
    std::uint64_t lookups = 0, indexed = 0; // tickets a cancel looked up, orders put on their tick
    std::uint64_t lot_looks = 0; // a lot counted at a price
    std::uint64_t marks = 0, rounds = 0; // prices put on their tick, rounds opened
    std::uint64_t rechecked = 0; // repeated calls that asked each lot whether its exit stands
    std::uint64_t asked = 0; // lots, calls, ended calls and the orders of a name gone over
    std::uint64_t listed = 0; // rows of the host's list of open lots gone over
    std::uint64_t queued = 0; // waiting orders gone over to find the one with a ticket
    std::uint64_t ranked = 0; // lots put in the order of the table of names
    inline static thread_local TradeWork* active = nullptr;
    // Looks at a lot while the waiting closes of ended lots are put to sleep.
    std::uint64_t spent_looks = 0;
};

// Builds with assertions count their work for the tests that bound it.
inline void count_work([[maybe_unused]] std::uint64_t TradeWork::* field,
                       [[maybe_unused]] std::uint64_t rows = 1) {
#ifndef NDEBUG
    if (auto* work = TradeWork::active) work->*field += rows;
#endif
}

// Scientific notation keeps the shortest digits separate from the scale,
// even when the price and the quantity step are many powers of ten apart.
struct SizeDecimal {
    std::uint64_t digits = 0;
    int power = 0;

    constexpr SizeDecimal(std::uint64_t digits, int power) noexcept : digits(digits), power(power) {}

    explicit SizeDecimal(double value) noexcept;

    // The shortest spelling needs one fractional place per negative power of ten.
    constexpr int decimal_places() const noexcept { return std::max(0, -power); }

private:
    static SizeDecimal split(double value) noexcept {
        SizeDecimal result{0, 0};
        char text[32];
        const auto end = std::to_chars(text, text + sizeof text, value,
                                       std::chars_format::scientific).ptr;
        const auto e = std::find(text, end, 'e');
        std::from_chars(e + (e[1] == '+' ? 2 : 1), end, result.power);
        for (auto p = text; p != e; ++p) {
            if (*p == '.') continue;
            result.digits = result.digits * 10 + (*p - '0');
            if (p != text) --result.power;
        }
        return result;
    }

public:
    // Divide before appending each zero. Only the remainder needs to
    // fit in an integer, even for the largest amount and smallest step.
    template<class Count>
    constexpr std::optional<Count> whole(const SizeDecimal& grid, double* overflow = nullptr,
                                         double* covering = nullptr) const noexcept {
        auto dividend = digits;
        for (int p = power; p < grid.power; ++p) dividend /= 10;
        constexpr auto maximum = static_cast<std::uint64_t>(std::numeric_limits<Count>::max());
        auto count = dividend / grid.digits;
        auto remainder = dividend % grid.digits;
        int p = grid.power;
        for (; p < power && count <= maximum; ++p) {
            const auto next = remainder * 10;
            const auto digit = next / grid.digits;
            if (count > (maximum - digit) / 10) break;
            count = count * 10 + digit;
            remainder = next % grid.digits;
        }
        if (p >= power && count <= maximum) {
            // A shortest decimal has no trailing zero. Cutting any of its
            // digits leaves a fraction even if the remaining digits divide evenly.
            if (covering) *covering = static_cast<double>(count + (power < grid.power || remainder));
            return static_cast<Count>(count);
        }
        if (overflow) finish_quotient(count, remainder, grid.digits, p, *overflow);
        return std::nullopt;
    }

private:
    // Only an oversized order needs a floating quotient. Append all the
    // remaining digits before the one conversion, including the digit
    // that would have overflowed the count.
    void finish_quotient(std::uint64_t count, std::uint64_t remainder, std::uint64_t divisor,
                         int p, double& overflow) const noexcept {
        if (TradeWork::active) ++TradeWork::active->quotients;
        char text[634];
        auto end = std::to_chars(text, text + sizeof text, count).ptr;
        for (; p < power; ++p) {
            remainder *= 10;
            *end++ = static_cast<char>('0' + remainder / divisor);
            remainder %= divisor;
        }
        std::from_chars(text, end, overflow);
    }
};

namespace money_detail {

// Reuse a conversion only for the very same input bits. Interleaved
// books share a fixed number of slots and never retain a book or lot.
template<class Value, std::size_t Inputs, std::size_t Slots>
class Recent {
    using Key = std::array<double, Inputs>;
    struct Entry { Key key; Value value; };
    std::array<std::optional<Entry>, Slots> entries_{};
    std::size_t next_ = 0;

public:
    template<class Compute>
    Value get(const Key& key, Compute compute) noexcept {
        for (const auto& entry : entries_)
            if (entry && std::memcmp(entry->key.data(), key.data(), Inputs * sizeof(double)) == 0)
                return entry->value;
        const auto result = compute();
        entries_[next_] = Entry{key, result};
        next_ = (next_ + 1) % Slots;
        return result;
    }
};

inline thread_local Recent<SizeDecimal, 1, 2> sizes;
inline thread_local Recent<double, 3, 4> amounts;

// Scale an integer by powers of two and five. The caller asks for two
// extra bits. Merge any discarded fraction into the last bit so an exact
// half remains distinguishable from a value just above it.
inline std::uint64_t scaled_integer(std::uint64_t value, int twos, int fives) noexcept {
    // Thirteen factors of five fit in one word.
    static constexpr std::uint32_t powers[] = {
        1, 5, 25, 125, 625, 3125, 15625, 78125, 390625, 1953125,
        9765625, 48828125, 244140625, 1220703125
    };
    // At most 1074 binary places, two rounding bits and a 64-bit input.
    // Start on a word boundary and remove the excess after division.
    std::uint32_t words[36]{};
    const int offset = std::max(0, (twos + 31) / 32);
    const int discard = offset * 32 - twos;
    words[offset] = static_cast<std::uint32_t>(value);
    words[offset + 1] = static_cast<std::uint32_t>(value >> 32);
    int size = offset + 2;
    std::uint32_t tail = 0;
    while (fives > 0) {
        const int n = std::min(fives, 13);
        std::uint64_t carry = 0;
        for (int i = 0; i < size; ++i) {
            carry += std::uint64_t{words[i]} * powers[n];
            words[i] = static_cast<std::uint32_t>(carry);
            carry >>= 32;
        }
        if (carry) words[size++] = static_cast<std::uint32_t>(carry);
        fives -= n;
    }
    while (fives < 0) {
        const int n = std::min(-fives, 13);
        std::uint64_t remainder = 0;
        for (int i = size - 1; i >= 0; --i) {
            const auto part = (remainder << 32) | words[i];
            words[i] = static_cast<std::uint32_t>(part / powers[n]);
            remainder = part % powers[n];
        }
        tail |= static_cast<std::uint32_t>(remainder);
        while (size > 1 && !words[size - 1]) --size;
        fives += n;
    }
    const int low = discard / 32;
    const int bits = discard % 32;
    for (int i = 0; i < low; ++i) tail |= words[i];
    tail |= words[low] & ((std::uint32_t{1} << bits) - 1);
    std::uint64_t result = 0;
    for (int i = size - 1; i > low; --i) result = (result << 32) | words[i];
    return (result << (32 - bits)) | (words[low] >> bits) | (tail != 0);
}

inline std::uint64_t nearest_even(std::uint64_t quarters) noexcept {
    return (quarters + 1 + ((quarters >> 2) & 1)) >> 2;
}

// Resolve the decimal interval when the scale or the count of units
// needs more bits than a double can hold.
inline double rounded_fraction(double amount, int precision) noexcept {
    const int top = std::ilogb(amount);
    const int exponent = std::max(-1074, top - 52);
    const auto mantissa = static_cast<std::uint64_t>(std::ldexp(amount, -exponent));

    // Start with the decade of the leading binary bit. The full amount can
    // be one decade higher. A step finer than 1e-323 already identifies
    // every double, so there is then nothing to cut.
    const int decade = static_cast<int>(std::floor(top * 0.30103));
    int places = std::max(0, precision - 1 - decade);
    if (places > 324) return amount;
    const auto scale = [&](std::uint64_t quarters) {
        return scaled_integer(quarters, exponent + places + 1, places + 1);
    };
    auto center = scale(4 * mantissa);
    std::uint64_t limit = 40;
    for (int i = 0; i < precision; ++i) limit *= 10;
    if (places && center >= limit) {
        --places;
        center = scale(4 * mantissa);
    }
    if (places > 323) return amount;

    // Find the decimals with one extra digit that read back as this double.
    // The endpoints belong to an even mantissa. At a power of two the gap
    // to the previous double can be half the gap to the next.
    const bool narrower = mantissa == (std::uint64_t{1} << 52) && exponent > -1074;
    const auto low = (scale(4 * mantissa - (narrower ? 1 : 2)) + 3 + (mantissa & 1)) >> 2;
    const auto high = (scale(4 * mantissa + 2) - (mantissa & 1)) >> 2;
    if ((low + 9) / 10 <= high / 10) return amount;

    // If none fits, the shortest decimal cannot cross a halfway point.
    // Otherwise cut the nearest one, including a tie just above the input.
    const auto extra = low > high ? center >> 2 : std::clamp(nearest_even(center), low, high);
    const auto count = (extra + 5) / 10;
    if (!count || !places) return static_cast<double>(count);

    // The cut can cross a power of two in either direction. Start one
    // exponent lower and keep the discarded bits until the final round.
    int unit = std::max(-1074, exponent - 1);
    auto result = scaled_integer(count, 2 - unit - places, -places);
    while (result >= (std::uint64_t{1} << 55)) {
        result = (result >> 1) | (result & 1);
        ++unit;
    }
    return std::ldexp(static_cast<double>(nearest_even(result)), unit);
}

inline double round_amount(double value, double amount, double digits) noexcept {
    const int precision = static_cast<int>(std::max(-1.0, digits));

    // Powers through 10^22 are exact. With at most fourteen digits the
    // spacing of doubles is less than a tenth of the rounding step.
    if (precision > 0 && precision <= 14) {
        static constexpr std::array powers{
            1.0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
            1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22
        };
        const double first = powers[static_cast<std::size_t>(precision - 1)];
        if (amount >= first) return std::round(value);
        // Keep the product that selected the upper bound. At the end of
        // the search it is the amount in units of the chosen scale.
        auto low = powers.begin() + 1;
        auto scale = powers.end();
        double scaled = 0;
        while (low != scale) {
            const auto mid = low + (scale - low) / 2;
            const double product = amount * *mid;
            if (product < first) low = mid + 1;
            else {
                scale = mid;
                scaled = product;
            }
        }
        if (scale != powers.end()) {
            const double factor = *scale;
            const double units = std::floor(scaled);
            // Compare in the original units. If the decimal half reads
            // back as this double, it is the shortest decimal at the cut.
            const double up = amount >= (units + 0.5) / factor;
            return std::copysign((units + up) / factor, value);
        }
    }
    return std::copysign(rounded_fraction(amount, precision), value);
}

} // namespace money_detail

inline SizeDecimal::SizeDecimal(double value) noexcept
    : SizeDecimal(money_detail::sizes.get({value}, [value] { return split(value); })) {}

inline double rounded_money(double value, double digits = 10) noexcept {
    if (!std::isfinite(value) || value == 0.0 || !(digits < 17)) return value;
    const double amount = std::abs(value);
    if (amount >= 0x1p52) return value;
    return money_detail::amounts.get({value, digits, static_cast<double>(std::fegetround())},
        [=] { return money_detail::round_amount(value, amount, digits); });
}

// A percentage fee first prices one unit in account currency. Every kind
// is booked once, here: a fixed fee per order with more digits than the
// booking keeps is booked like the other two.
inline double fill_commission(CommissionType kind, double value, double price,
                              double point_value, double rate, double units) noexcept {
    switch (kind) {
    case CommissionType::PERCENT:
        return rounded_money(rounded_money(price * point_value * rate * (value / 100.0)) * units);
    case CommissionType::CASH_PER_ORDER: return rounded_money(value);
    case CommissionType::CASH_PER_CONTRACT: return rounded_money(units * value);
    }
    // Internal fallback: no visible output.
    return std::numeric_limits<double>::quiet_NaN();
}

// Divide quantities as whole counts of 0.00000001 units.
inline constexpr double quantity_unit = 0.00000001;

// A step travels with its shortest decimal. The unit grids are exact
// constants; leave an invalid declaration for the caller to diagnose.
class SizeStep {
    double value_;
    SizeDecimal decimal_;

public:
    constexpr SizeStep(double value = 0) noexcept
        : value_(value),
          decimal_(value == 1 ? SizeDecimal{1, 0}
                 : value == quantity_unit ? SizeDecimal{1, -8}
                 : value > 0 && std::isfinite(value) ? SizeDecimal(value) : SizeDecimal{0, 0}) {}

    constexpr operator double() const noexcept { return value_; }
    const SizeDecimal& decimal() const noexcept { return decimal_; }
};

// The quote and admission must cut the same magnitude. Tolerance can
// reach only the nearest unit, and cannot promote a sub-unit request.
inline double quantity_before_cut(double value, double tolerance) noexcept {
    if (!(tolerance > 0.0 && std::abs(value) >= quantity_unit)) return value;
    const double nearest = std::round(value / quantity_unit) * quantity_unit;
    return std::abs(nearest - value) <= tolerance ? nearest : value;
}

// A finite native size can overflow when divided by 1e-8. Count in blocks
// of 2^27 units (a block is larger than one), rounding only the remainder.
// The common binary scale cancels exactly in the ratio of two counts.
inline constexpr double quantity_block = 0x1p27;

inline double scaled_quantity_count(double size) noexcept {
    // A power-of-two scale moves the binary point without moving a tie.
    // Keep the block split where the unscaled count could overflow.
    if (std::abs(size) <= 0x1p990)
        return std::round(size / quantity_unit) / quantity_block;
    double blocks;
    const double tail = std::modf(size / (quantity_block * quantity_unit), &blocks);
    return blocks + std::round(tail * quantity_block) / quantity_block;
}

inline double quantity_count(double size) noexcept {
    return scaled_quantity_count(size) * quantity_block;
}

// Keep both operands: dividing the fee first can move a share off a decimal tie.
struct CommissionBasis {
    double amount = 0.0;
    double count = 0.0;

    // Both counts use the same binary scale, even below one quantity unit.
    // An order of units below zero counts them so, and its lots add up to it.
    double share_for_count(double units) const noexcept {
        constexpr double least = 1.0 / quantity_block;
        const double whole = count < 0 ? std::min(-least, count) : std::max(least, count);
        return rounded_money((units / whole) * amount);
    }

    // Each lot gets a rounded share of the order. For an opening this
    // share and its original count are the basis for every later cut.
    CommissionBasis portion(double size) const noexcept {
        const double units = scaled_quantity_count(size);
        return {share_for_count(units), units};
    }
};

inline CommissionBasis commission_basis(double whole, double all) noexcept {
    return {whole, scaled_quantity_count(all)};
}

inline double commission_share(CommissionBasis basis, double part) noexcept {
    // Even a one-unit denominator gives a finite ratio in this range.
    // A positive sign on the ratio preserves either sign of a zero fee.
    if (basis.amount == 0.0 && !std::signbit(part) && part <= 0x1p990)
        return basis.amount;
    return basis.portion(part).amount;
}

// The opening charge is already paid. Move only the decrease in the
// outstanding fee to closed profit; successive cuts cancel at each boundary.
// The trade list quotes each cut independently with commission_share.
inline double released_entry_fee(CommissionBasis basis, double before, double after) noexcept {
    return commission_share(basis, before) - commission_share(basis, after);
}

inline double after_fees(double gross, double entry, double exit) noexcept {
    return gross - entry - exit;
}

struct Reduce { double units; };
struct BookSteps;

// Excursions are nonnegative magnitudes. The opening fee was paid before
// either extreme; the closing fee belongs only to the realized result.
inline double runup_after_fee(double gain, double unit_fee, double units) noexcept {
    return std::max(rounded_money((gain - unit_fee) * units), 0.0);
}

inline double drawdown_after_fee(double loss, double unit_fee, double units) noexcept {
    return std::max(rounded_money((loss + unit_fee) * units), 0.0);
}

// One signed amount. Keep the rounding error of an addition so that closing
// a large position cannot erase the smaller quantity that should open.
struct Transact {
    double signed_units;
    double roundoff = 0.0;

    static Transact sum(double left, double right) noexcept {
        const double total = left + right;
        const double right_high = total - left;
        return {total, (left - (total - right_high)) + (right - right_high)};
    }

    // The FIFO walk has already charged the close, including any lot-grid
    // adjustment. Only a crossing of the book can open the remaining flow.
    double opening_magnitude(double remaining) const noexcept {
        return std::max(0.0, remaining + (signed_units < 0.0 ? -roundoff : roundoff));
    }
};

// A pure quantity transition. The plan has no identity, queue lifetime,
// accounting, policy or validity promise; callers apply it synchronously to
// the authoritative position after their own preconditions pass.
class Plan {
public:
    double before() const noexcept { return before_; }
    double after() const noexcept { return after_; }
    double close_units() const noexcept { return close_units_; }
    double open_units() const noexcept { return open_units_; }
    bool no_effect() const noexcept { return before_ == after_; }

private:
    friend std::optional<Plan> plan(double, Reduce, BookSteps) noexcept;
    friend std::optional<Plan> plan(double, Transact, BookSteps) noexcept;
    Plan(double before, double after, double close_units, double open_units) noexcept
        : before_(before), after_(after), close_units_(close_units),
          open_units_(open_units) {}
    const double before_;
    const double after_;
    const double close_units_;
    const double open_units_;
};

inline bool finite(double value) noexcept { return std::isfinite(value); }

// Round half up to ten significant digits, never coarser than one currency unit.
inline double money_round(double value) noexcept {
    return rounded_money(value);
}

// Round the money, then take the per-order fee off it. Nothing is rounded after that.
inline double budget_after_fee(double budget, double fee_per_order) noexcept {
    return money_round(budget) - fee_per_order;
}

// Reject a negative order quote before fees or a step cut can hide it.
inline double sizing_unit_value(double price, double point_value, double fx) {
    if (price < 0.0)
        throw coded<std::runtime_error>(RunFailureCode::strategy_runtime_error, {},
                                        "RE10024: negative price for cash sizing");
    return price * point_value * fx;
}

// The cost before fees is kept separately for conversion checks.
struct UnitCost {
    double bare;
    double total;

    double units(double budget) const noexcept { return bare == 0.0 ? 0.0 : budget / total; }
};

inline std::optional<Plan> plan(double position, Reduce request, double step = 0.0) noexcept;
inline std::optional<Plan> plan(double position, Transact request, double step = 0.0) noexcept;

// Admission and maintenance read the price selected for settlement. A fill
// observation already includes any price improvement or market slippage.
template<class Fill>
inline double booked_fill_price(const Fill& fill) noexcept {
    return fill.resolved_price;
}

// Build both prices from one half-up tick index. Adding a floating-point
// price offset to the mark can put the quote on the wrong side of a tie.
struct TickQuote {
    double mark, slipped;
};

inline double tick_index(double value, double tick) noexcept {
    // Without a tick, prices themselves are the comparison coordinates.
    return tick == 0.0 ? value : std::floor(value / tick + 0.5);
}

// The price a tick index stands for; the inverse of tick_index.
inline double tick_price(double index, double tick) noexcept {
    return tick == 0.0 ? index : index * tick;
}

// A buy needs a lower tick, a sale a higher one. Equality is enough.
inline double limit_tick(double level, double direction, double depth) noexcept {
    return level - direction * depth;
}

// Mark-only callers can discard the slipped price, including its addition.
[[gnu::always_inline]] inline TickQuote nearest_tick(double value, double tick, double signed_slippage) noexcept {
    if (!finite(value) || !finite(tick) || !(tick > 0.0)) return {value, value};
    const double ticks = tick_index(value, tick);
    return {ticks * tick, (ticks + signed_slippage) * tick};
}

// Openings and margin calls use the same price limit. The quantity has already
// been chosen; a step cannot change either money round.
inline double opening_price_limit(double funds, double units, double rate) noexcept {
    return money_round(money_round(funds / rate) / units);
}

inline double money_short(double available, double need, std::optional<double>) noexcept {
    return need - available;
}

// Round the requirement, then the difference. The equity
// itself is the same unrounded mark used at admission.
inline double margin_shortfall(double required, double equity) noexcept {
    return money_round(money_round(required) - equity);
}

// Only a positive difference can trigger a call. Rounding preserves sign,
// so a surplus never needs the second round when sizing a call.
inline double positive_margin_shortfall(double required, double equity) noexcept {
    const double difference = money_round(required) - equity;
    return difference > 0.0 ? money_round(difference) : 0.0;
}

// Price one unit in account money before applying the margin fraction.
inline double margin_per_unit(double price, double point_value, double fx, double fraction) noexcept {
    return price * point_value * fx * fraction;
}

inline bool price_fits(double equity, double units, double rate, double price,
                       std::optional<double> step) noexcept {
    if (!(rate > 0.0) || !finite(units) || !(units > 0.0) || !finite(price)) return true;
    return !(money_short(opening_price_limit(equity, units, rate), price, step) > 0.0);
}

template<class Money>
inline bool opening_fits(double units, double price, double point_value, double fx,
                         double rate, double send_close_equity, Money money) noexcept {
    return !(rate > 0.0) || money(std::abs(units) * price * point_value * fx * rate)
        <= money(send_close_equity);
}

inline bool opening_fits(double units, double price, double point_value, double fx,
                         double rate, double send_close_equity) noexcept {
    return opening_fits(units, price, point_value, fx, rate, send_close_equity,
                        [](double amount) { return amount; });
}

// The projection splits the transaction. The margin covers the opening part and the units already held on its side.
struct SubmitFunds {
    double mark, long_scale, short_scale, equity, slipped;

    SubmitFunds(TickQuote quote, double point_value, double fx,
                double long_rate, double short_rate, double funds) noexcept
        : mark(quote.mark), long_scale(point_value * fx * long_rate),
          short_scale(point_value * fx * short_rate), equity(funds), slipped(quote.slipped) {}

    SubmitFunds(double price, double point_value, double fx,
                double long_rate, double short_rate, double funds) noexcept
        : SubmitFunds({price, price}, point_value, fx, long_rate, short_rate, funds) {}

    double required(double live, double opening) const noexcept {
        if (opening == 0.0) return 0.0;
        const double held = std::max(0.0, opening > 0.0 ? live : -live);
        const double scale = opening > 0.0 ? long_scale : short_scale;
        return (held + std::abs(opening)) * scale * mark;
    }

    // Only the opening is priced at the order's quote. Value lots already
    // held on its side at the send mark, without rounding their cost.
    double opening_equity(double live, Transact flow) const noexcept {
        const double held = flow.signed_units > 0.0 ? std::max(0.0, live) : std::min(0.0, live);
        return equity - required(0.0, held);
    }

    // A money shortfall reduces the transaction to its signed close.
    Transact admit(const Plan& change, Transact flow, double margin,
                   std::optional<double> grid = std::nullopt) const noexcept;

    Transact admit(double held, Transact flow,
                   std::optional<double> grid = std::nullopt) const noexcept {
        const auto change = plan(held, flow, grid.value_or(0.0));
        if (!change) return {0.0};
        return admit(*change, flow, required(held, change->open_units()), grid);
    }
};

// The book and an order can spell the same number of steps differently.
// Count before comparing them. The caller supplies the declared step.
inline double held_step_count(double units, double step) noexcept {
    return std::round(std::abs(units) / step);
}

inline double asked_step_count(double units, const SizeStep& step, double* covering = nullptr) noexcept;

// Cut the decimal restore just like a requested size, before multiplying.
inline double shortfall_steps(double restore, const SizeStep& step, double multiple,
                              double* covering = nullptr) noexcept {
    const double count = asked_step_count(restore, step, covering);
    // Beyond the signed book count every representable quotient is already
    // whole. Keep the amount until the order is limited to the holding.
    return multiple * (std::isfinite(count) ? count : restore / step);
}

// Multiply the whole steps, but cover any fraction left over.
// A shortage below one step still calls for one whole unit.
inline double margin_steps(double restore, const SizeStep& step, double multiple) noexcept {
    double covering = 0.0;
    const double steps = shortfall_steps(restore, step, multiple, &covering);
    if (steps == 0.0) return std::max(1.0, held_step_count(1.0, step));
    return std::max(steps, covering);
}

// The same binary64 grid test governs submission and the cut at settlement.
inline bool on_quantity_grid(double q, double step) noexcept {
    if (!std::isfinite(q) || !std::isfinite(step) || step <= 0.0) return false;
    const double abs_q = std::abs(q);
    const double n = held_step_count(abs_q, step);
    if (!std::isfinite(n) || n < 1.0 || n > 0x1p53) return false;
    const double g = n * step;
    if (!std::isfinite(g)) return false;
    const double err = std::abs(abs_q - g);
    const double span = std::max(abs_q, std::abs(g));
    const double ulp = std::nextafter(span, std::numeric_limits<double>::infinity()) - span;
    const double ulp_bound = 4.0 * ulp;
    const double half_step = step / 2.0;
    if (!std::isfinite(err) || !std::isfinite(ulp_bound) || !std::isfinite(half_step))
        return false;
    return err <= ulp_bound && err < half_step;
}

inline double step_units(double count, const SizeStep& step) noexcept {
    // Report to the nearest 1e-8 unit, decimal halves going up. The
    // book itself spends the original count of declared steps.
    if (!step || !count) return 0;
    const auto& scale = step.decimal();
    long double printed = static_cast<long double>(count) * scale.digits;
    for (int p = scale.power; p < -8; ++p) printed /= 10;
    for (int p = -8; p < scale.power; ++p) printed *= 10;
    return static_cast<double>(std::round(printed)) * quantity_unit;
}

inline constexpr std::int64_t max_exact_steps = std::int64_t{1} << 53;

inline std::optional<std::int64_t> grid_count(double q, double step) noexcept {
    if (!on_quantity_grid(q, step)) return std::nullopt;
    return static_cast<std::int64_t>(held_step_count(q, step));
}

inline int compare_quantity(double left, double right, double step) noexcept {
    // Without a declared step, compare the whole units held by the book.
    if (step == 0) step = quantity_unit;
    const auto a = grid_count(left, step);
    const auto b = grid_count(right, step);
    if (a && b) return (*a > *b) - (*a < *b);
    return (left > right) - (left < right);
}

// Can a reduction still make progress at this FIFO prefix in binary64?
// This is a refusal check, not a conversion of the prefix to book steps.
inline bool can_charge(double prefix, double lot, double requested, double tolerance) noexcept {
    const double rest = requested - prefix;
    if (prefix != 0 && rest <= tolerance && lot > tolerance) return true;
    const double part = lot - rest > tolerance ? rest : lot;
    const double next = prefix + part;
    if (!std::isfinite(next) || lot - part == lot || (next == part && prefix > tolerance)) return false;
    return lot <= tolerance || (next != prefix && (rest < lot || requested - next != rest));
}

// Rule 21b: count whole restore steps before applying the multiple.
inline double margin_units(double restore, std::optional<double> quantity_step,
                           double multiple) noexcept {
    // An overflowing restore stays unbounded until capped by the book.
    if (!finite(restore)) return restore;
    const SizeStep step = quantity_step.value_or(quantity_unit);
    return step_units(margin_steps(restore, step, multiple), step);
}

// A book has a step count only if every lot has one. This local sum is
// reversible: a margin check can see a whole-step book again as soon as
// the last fractional lot leaves, even partway through a single fill.
struct BookSteps {
    double grid = 0.0;
    double count = 0.0;
    std::size_t fractional = 0;

    double step() const noexcept { return fractional == 0 ? grid : 0.0; }

    static BookSteps single(double units, double step) noexcept {
        if (!(step > 0.0)) return {};
        if (!on_quantity_grid(units, step)) return {step, 0.0, 1};
        return {step, held_step_count(units, step)};
    }

    void add(double units) noexcept {
        const auto lot = single(units, grid);
        if (count <= max_exact_steps) {
            const auto total = static_cast<std::int64_t>(count) + static_cast<std::int64_t>(lot.count);
            count = total > max_exact_steps ? std::numeric_limits<double>::infinity()
                                            : static_cast<double>(total);
        }
        fractional += lot.fractional;
    }

    void remove(double units) noexcept {
        const auto lot = single(units, grid);
        count -= lot.count;
        fractional -= lot.fractional;
    }

    template<class Lots, class Member>
    static BookSteps from(const Lots& lots, double step, Member member) {
        BookSteps book{step};
        if (!(step > 0.0)) return {};
        for (const auto& lot : lots)
            if (member(lot)) book.add(lot.qty);
        return book;
    }

    template<class Lots>
    static BookSteps from(const Lots& lots, double step) {
        return from(lots, step, [](const auto&) { return true; });
    }

    // A whole book is published from its count, not a sum of printed sizes.
    double units(double sum) const noexcept {
        return step() > 0 && std::isfinite(count) ? std::copysign(step_units(count, grid), sum) : sum;
    }

    // A projection has movements but no new lots yet. Start from the
    // live book's signed count, keeping an exact book exact.
    BookSteps projected(double live, double position) const noexcept {
        if (!(step() > 0.0) || position == live) return *this;
        const double change = position - live;
        return {grid, std::abs(std::copysign(count, live)
                              + std::copysign(held_step_count(change, grid), change))};
    }
};

// Cut the request's shortest decimal to whole steps. A rounded binary
// product can fall below a step boundary and must not round back up.
inline std::optional<std::int64_t> whole_steps(double units, const SizeStep& step,
                                               double* covering = nullptr) noexcept {
    const double magnitude = std::abs(units);
    if (!(step > 0.0) || !std::isfinite(step) || !std::isfinite(magnitude) || magnitude < step)
        return 0;

    return SizeDecimal(magnitude).whole<std::int64_t>(step.decimal(), nullptr, covering);
}

inline double asked_step_count(double units, const SizeStep& step, double* covering) noexcept {
    const auto count = whole_steps(units, step, covering);
    return count ? static_cast<double>(*count) : std::numeric_limits<double>::infinity();
}

// Holds the product of a count of steps and a shortest decimal's digits.
__extension__ typedef unsigned __int128 WideCount;

// The whole steps in `part` out of `whole` of a count of steps. Both count by
// their shortest digits, so 0.3 out of 100 is 0.3 percent and not the double
// below it. A share that ends a millionth of a step or less below a whole step
// has that step. Without a value the share has more steps than a book counts.
inline std::optional<std::int64_t> share_steps(std::int64_t steps, double part, double whole) noexcept {
    if (steps <= 0 || !(part > 0)) return 0;
    if (!std::isfinite(part)) return std::nullopt;
    const SizeDecimal share(part), all(whole);
    auto product = WideCount{static_cast<std::uint64_t>(steps)} * share.digits;
    WideCount one = all.digits;
    // Bring both to the same power of ten. Past the room for one more digit
    // the share is out of a book's reach or far below one step.
    constexpr WideCount room = ~WideCount{0} / 10;
    for (int p = all.power; p < share.power; ++p) {
        if (product > room) return std::nullopt;
        product *= 10;
    }
    for (int p = share.power; p < all.power; ++p) {
        if (one > room) return 0;
        one *= 10;
    }
    auto count = product / one;
    if (one - product % one <= one / 1'000'000) ++count;
    if (count > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) return std::nullopt;
    return static_cast<std::int64_t>(count);
}

// Spend an order against one holding or against successive FIFO lots.
// Positive steps belong to the order, negative steps to the surviving lot.
// A whole lot keeps its booked quantity. The cut charges the order exactly.
// A book off the grid supplies a zero step, so the order is spent exactly.
class StepBalance {
public:
    StepBalance(double requested, double step) noexcept
        : step_(on_quantity_grid(requested, step) ? step : 0.0),
          left_(counted() ? held_step_count(requested, step_) : 0.0) {}

    bool counted() const noexcept { return step_ > 0.0; }
    double step() const noexcept { return step_; }
    void exact() noexcept { step_ = 0.0; left_ = 0.0; }
    bool unspent() const noexcept { return left_ > 0.0; }
    double remaining() const noexcept { return step_units(std::max(0.0, left_), step_); }
    // Subtraction in units belongs only to an unstepped book.
    static double uncharged(double requested, double closed) noexcept {
        return std::max(0.0, requested - closed);
    }
    double kept() const noexcept {
        return left_ < 0.0 ? step_units(-left_, step_) : 0.0;
    }

    double take(double held, double steps, double requested, double& closed) noexcept {
        if (!std::isfinite(steps)) return 0;
        const auto before = static_cast<std::int64_t>(left_);
        left_ = static_cast<double>(before - static_cast<std::int64_t>(steps));
        const double amount = left_ < 0.0 ? step_units(before, step_) : held;
        const auto asked = static_cast<std::int64_t>(held_step_count(requested, step_));
        closed = unspent() ? step_units(asked - static_cast<std::int64_t>(left_), step_) : requested;
        return amount;
    }

    double take(double held, double requested, double& closed) noexcept {
        return take(held, held_step_count(held, step_), requested, closed);
    }

    void spend(double units) noexcept {
        const auto delta = static_cast<std::int64_t>(held_step_count(units, step_));
        left_ = static_cast<double>(static_cast<std::int64_t>(left_) - delta);
    }

    // Both operands are order quantities here. An exact deduction must
    // never be rounded just because the other order is on the grid.
    static bool count_pair(double first, double second, double step) noexcept {
        return on_quantity_grid(first, step) && on_quantity_grid(second, step);
    }

    static double difference(double before, double deduct, BookSteps book) noexcept {
        const double step = book.step();
        const auto taken = grid_count(deduct, step);
        if (!taken || !std::isfinite(book.count)) return before - deduct;
        return step_units(std::max<std::int64_t>(0, static_cast<std::int64_t>(book.count) - *taken), step);
    }

    static double difference(double before, double deduct, double step) noexcept {
        return difference(before, deduct, BookSteps::single(before, step));
    }

    static double sum(double first, double second, double step) noexcept {
        const auto a = grid_count(first, step);
        const auto b = grid_count(second, step);
        if (!a || !b) return first + second;
        const auto total = *a + *b;
        // Past 2^53 steps a count is no longer exact. Add the quantities as
        // off the grid, as a book does once its count leaves that range
        // (BookSteps::add): an infinite total would refuse a finite fill.
        return total > max_exact_steps ? first + second : step_units(total, step);
    }

private:
    double step_, left_;
};

inline std::optional<Plan> plan(double signed_position, Reduce request, BookSteps book) noexcept {
    if (!finite(signed_position) || !finite(request.units) || request.units < 0.0)
        return std::nullopt;
    const double exposure = std::abs(signed_position);
    const double close = std::min(request.units, exposure);
    const double signed_close = signed_position > 0.0 ? -close
                              : signed_position < 0.0 ? close : 0.0;
    // Keep the representability check even when the split uses steps.
    const double after = signed_position + signed_close;
    if (!finite(after) || !finite(close) || !finite(signed_close))
        return std::nullopt;
    if (request.units > 0.0 && signed_position != 0.0 && after == signed_position)
        return std::nullopt;
    StepBalance balance(request.units, std::isfinite(book.count) ? book.step() : 0.0);
    if (balance.counted()) {
        double charged = 0.0;
        balance.take(book.units(exposure), book.count, request.units, charged);
        return Plan(signed_position, std::copysign(balance.kept(), signed_position), charged, 0.0);
    }
    return Plan(signed_position, after, close, 0.0);
}

inline std::optional<Plan> plan(double signed_position, Transact request, BookSteps book) noexcept {
    if (!finite(signed_position) || !finite(request.signed_units))
        return std::nullopt;
    const double total = signed_position + request.signed_units;
    const double after = request.roundoff == 0.0 ? total : total + request.roundoff;
    if (!finite(after)) return std::nullopt;
    if (request.signed_units != 0.0 && after == signed_position)
        return std::nullopt; // nonzero request was absorbed by binary64

    double close = 0.0;
    double open = request.signed_units;
    if (signed_position != 0.0 && request.signed_units != 0.0
        && ((signed_position > 0.0) != (request.signed_units > 0.0))) {
        const double units = std::abs(request.signed_units);
        StepBalance balance(units, std::isfinite(book.count) ? book.step() : 0.0);
        if (balance.counted()) {
            balance.take(std::abs(signed_position), book.count, units, close);
            open = std::copysign(balance.remaining(), request.signed_units);
            return Plan(signed_position, open + std::copysign(balance.kept(), signed_position),
                        close, open);
        }
        close = std::min(std::abs(signed_position), units);
        const double remaining = close < std::abs(signed_position) ? 0.0
            : request.opening_magnitude(units - close);
        open = request.signed_units < 0.0 ? -remaining : remaining;
    }
    if (!finite(close) || close < 0.0 || !finite(open)) return std::nullopt;
    return Plan(signed_position, after, close, open);
}

inline std::optional<Plan> plan(double position, Reduce request, double step) noexcept {
    return plan(position, request, BookSteps::single(position, step));
}

inline std::optional<Plan> plan(double position, Transact request, double step) noexcept {
    return plan(position, request, BookSteps::single(position, step));
}

inline double share_step_count(double units, double step) noexcept {
    return std::max(1.0, asked_step_count(units, step));
}

// rate must be positive; the run spec rejects zero
struct MaintenanceTerms {
    double rate, multiple;

    bool fits(double equity, double left, double point_value, double fx, double price,
              std::optional<double> grid) const noexcept {
        return price_fits(equity, std::abs(left), point_value * fx * rate, price, grid);
    }

    double slice(double held, double mark, double point_value, double fx,
                 double equity, std::optional<double> quantity_step) const noexcept {
        return requested(held, mark, point_value, fx, equity, quantity_step);
    }

    // The amount can wait through other fills. Only the order, when
    // made, is limited to the book it will reduce.
    double requested(double held, double mark, double point_value, double fx,
                     double equity, std::optional<double> quantity_step) const noexcept {
        const double unit_margin = margin_per_unit(mark, point_value, fx, rate);
        if (!(rate > 0.0) || !finite(unit_margin) || !finite(held) || !held || !finite(equity))
            return 0.0;
        // The price keeps its sign in the requirement. Only the number of units is unsigned.
        const double required = std::abs(held) * mark * point_value * fx * rate;
        const double shortfall = positive_margin_shortfall(required, equity);
        if (!(shortfall > 0.0)) return 0.0;
        return margin_units(std::abs(shortfall / unit_margin), quantity_step, multiple);
    }

    double slice(double held, double mark, double point_value, double fx,
                 double equity, std::optional<double> quantity_step, BookSteps book) const noexcept {
        const double units = requested(held, mark, point_value, fx, equity, quantity_step);
        if (units == 0.0) return 0.0;
        const double available = book.units(std::abs(held));
        return std::min(available, units);
    }

    // Older callers can supply equity at a different mark. The execution
    // price cannot change a quantity already fixed by the check.
    double slice(double held, double mark, double point_value, double fx,
                 double equity, double equity_mark, double /*call_price*/,
                 std::optional<double> quantity_step) const noexcept {
        const double marked = equity + (mark - equity_mark) * held * point_value * fx;
        return slice(held, mark, point_value, fx, marked, quantity_step);
    }
};

inline Transact SubmitFunds::admit(const Plan& change, Transact flow, double margin,
                                   std::optional<double> grid) const noexcept {
    if (margin == 0.0 || money_short(equity, money_round(margin), grid) <= 0.0) return flow;
    return {std::copysign(change.close_units(), flow.signed_units)};
}

} // namespace pineforge::order_action
