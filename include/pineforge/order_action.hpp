#pragma once

#include <pineforge/run_failure.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <variant>

namespace pineforge {
enum class CommissionType { PERCENT = 0, CASH_PER_ORDER = 1, CASH_PER_CONTRACT = 2 };

inline namespace engine_script_run_v22 {
class NativeExecutionConsumer;

// Subscribe to completed stretches of the confirmed OHLC path. The
// applied hook still receives every execution at its own cursor.
void collect_fill_stretches(NativeExecutionConsumer&);
}
}

namespace pineforge::order_action {

// Scientific notation keeps the shortest digits separate from the scale,
// even when the price and the quantity step are many powers of ten apart.
struct SizeDecimal {
    std::uint64_t digits = 0;
    int power = 0;

    explicit SizeDecimal(double value) noexcept {
        char text[32];
        const auto end = std::to_chars(text, text + sizeof text, value,
                                       std::chars_format::scientific).ptr;
        const auto e = std::find(text, end, 'e');
        std::from_chars(e + (e[1] == '+' ? 2 : 1), end, power);
        for (auto p = text; p != e; ++p) {
            if (*p == '.') continue;
            digits = digits * 10 + (*p - '0');
            if (p != text) --power;
        }
    }

    // Divide before appending each zero. Only the remainder needs to
    // fit in an integer, even for the largest amount and smallest step.
    template<class Count>
    std::optional<Count> whole(const SizeDecimal& grid, double* overflow = nullptr) const noexcept {
        auto dividend = digits;
        for (int p = power; p < grid.power; ++p) dividend /= 10;
        // A binary64 quotient is below 2e308 / 4e-324.
        char text[634];
        auto end = std::to_chars(text, text + sizeof text, dividend / grid.digits).ptr;
        auto remainder = dividend % grid.digits;
        for (int p = grid.power; p < power; ++p) {
            remainder *= 10;
            *end++ = static_cast<char>('0' + remainder / grid.digits);
            remainder %= grid.digits;
        }
        Count count = 0;
        if (std::from_chars(text, end, count).ec == std::errc{}) return count;
        // The unit limit still needs the same quotient when the book count overflows.
        if (overflow) std::from_chars(text, end, *overflow);
        return std::nullopt;
    }
};

// Cut the shortest decimal, including a tie whose double lies just
// below the decimal halfway point. Keep all whole currency digits.
inline double rounded_money(double value, double digits = 10) noexcept {
    if (!std::isfinite(value) || value == 0.0) return value;
    const SizeDecimal amount(std::abs(value));
    int length = 1;
    for (auto n = amount.digits; n >= 10; n /= 10) ++length;
    // With no precision declared, fmin keeps the full decimal length.
    const int precision = static_cast<int>(std::fmin(digits, length));
    const int keep = std::max(precision, length + amount.power);
    if (length <= keep) return value;
    std::uint64_t divisor = 1;
    for (int i = keep; i < length; ++i) divisor *= 10;
    const auto leading = (amount.digits + divisor / 2) / divisor;
    char text[32];
    // A 64-bit count has at most 20 digits. This leaves room for the exponent.
    auto end = std::to_chars(text, text + 20, leading).ptr;
    *end++ = 'e';
    end = std::to_chars(end, text + sizeof text, amount.power + length - keep).ptr;
    double rounded = 0;
    std::from_chars(text, end, rounded);
    return std::copysign(rounded, value);
}

// A percentage fee first prices one unit in account currency.
inline double fill_commission(CommissionType kind, double value, double price,
                              double point_value, double rate, double units) noexcept {
    switch (kind) {
    case CommissionType::PERCENT:
        return rounded_money(rounded_money(price * point_value * rate * (value / 100.0)) * units);
    case CommissionType::CASH_PER_ORDER: return value;
    case CommissionType::CASH_PER_CONTRACT: return rounded_money(units * value);
    }
    // Derived from the general path (no special case); no TradingView reading; internal: no visible output
    return std::numeric_limits<double>::quiet_NaN();
}

// Recorded on TradingView (2026-12-15): divide whole units of 0.00000001.
inline constexpr double quantity_unit = 0.00000001;

// A finite native size can overflow when divided by 1e-8. Count in blocks
// of 2^27 units (a block is larger than one), rounding only the remainder.
// The common binary scale cancels exactly in the ratio of two counts.
inline constexpr double quantity_block = 0x1p27;

inline double scaled_quantity_count(double size) noexcept {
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

    // Each lot gets a rounded share of the order. For an opening this
    // share and its original count are the basis for every later cut.
    CommissionBasis portion(double size) const noexcept {
        const double units = scaled_quantity_count(size);
        // A native fill can be smaller than one quantity unit.
        const double whole = std::max(1.0 / quantity_block, count);
        return {rounded_money((units / whole) * amount), units};
    }
};

inline CommissionBasis commission_basis(double whole, double all) noexcept {
    return {whole, scaled_quantity_count(all)};
}

inline double commission_share(CommissionBasis basis, double part) noexcept {
    return basis.portion(part).amount;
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
    return std::floor(value / tick + 0.5);
}

// A buy needs a lower tick, a sale a higher one. Equality is enough.
inline double limit_tick(double level, double direction, double depth) noexcept {
    return level - direction * depth;
}

inline TickQuote nearest_tick(double value, double tick, double signed_slippage) noexcept {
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

// Price one unit in account money before applying the margin fraction.
inline double margin_per_unit(double price, double point_value, double fx, double fraction) noexcept {
    return price * point_value * fx * fraction;
}

inline bool price_fits(double equity, double units, double rate, double price,
                       std::optional<double> step) noexcept {
    if (!(rate > 0.0) || !finite(units) || !(units > 0.0)
        || !finite(price) || !(price > 0.0)) return true;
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

// Widen the shortest decimal that identifies each booked input, rather
// than carrying its binary representation error into a change of mark.
inline long double decimal_amount(double value) noexcept {
    char digits[32];
    const auto end = std::to_chars(digits, digits + sizeof digits, value,
                                   std::chars_format::general).ptr;
    long double amount = value;
    (void)std::from_chars(digits, end, amount);
    return amount;
}

// The book and an order can spell the same number of steps differently.
// Count before comparing them. The caller supplies the declared step.
inline double held_step_count(double units, double step) noexcept {
    return std::round(std::abs(units) / step);
}

inline double asked_step_count(double units, double step) noexcept;

// Cut the decimal restore just like a requested size, before multiplying.
inline double shortfall_steps(double restore, double step, double multiple) noexcept {
    return multiple * asked_step_count(restore, step);
}

// A shortfall smaller than a step calls for one whole unit.
// Derived: one unit on the book's grid buys at least one step.
inline double margin_steps(double restore, double step, double multiple) noexcept {
    const double steps = shortfall_steps(restore, step, multiple);
    return steps != 0.0 ? steps : std::max(1.0, held_step_count(1.0, step));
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

inline double step_units(double count, double step) noexcept {
    // A whole step must survive booking even when it is finer than the
    // fee unit. Keep the divisor positive for an empty, uncounted balance.
    const double unit = std::clamp(step, std::numeric_limits<double>::denorm_min(), quantity_unit);
    const double per_step = std::max(1.0, std::round(step * 1e8));
    return (count * per_step) * unit;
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
        count += lot.count;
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

    // Step counts govern allocation. The lots supply the booked amount.
    double units(double sum) const noexcept {
        return sum;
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
inline std::optional<std::int64_t> whole_steps(double units, double step) noexcept {
    const double magnitude = std::abs(units);
    if (!(step > 0.0) || !std::isfinite(step) || !std::isfinite(magnitude) || magnitude < step)
        return 0;

    return SizeDecimal(magnitude).whole<std::int64_t>(SizeDecimal(step));
}

inline double asked_step_count(double units, double step) noexcept {
    const auto count = whole_steps(units, step);
    return count ? static_cast<double>(*count) : std::floor(std::abs(units) / step);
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
    // A reversal spends the booked close first. Rebuilding the opening
    // from a step count can charge more than the submitted transaction.
    static double uncharged(double requested, double closed) noexcept {
        return std::max(0.0, requested - closed);
    }
    double kept() const noexcept {
        return left_ < 0.0 ? step_units(-left_, step_) : 0.0;
    }

    double take(double held, double steps, double requested, double& closed) noexcept {
        left_ -= steps;
        const double amount = left_ < 0.0 ? requested - closed : held;
        closed = unspent() ? closed + held : requested;
        return amount;
    }

    double take(double held, double requested, double& closed) noexcept {
        return take(held, held_step_count(held, step_), requested, closed);
    }

    void spend(double units) noexcept { left_ -= held_step_count(units, step_); }

    // Both operands are order quantities here. An exact deduction must
    // never be rounded just because the other order is on the grid.
    static bool count_pair(double first, double second, double step) noexcept {
        return on_quantity_grid(first, step) && on_quantity_grid(second, step);
    }

    static double difference(double before, double deduct, BookSteps book) noexcept {
        const double step = book.step();
        if (!on_quantity_grid(deduct, step)) return before - deduct;
        return step_units(std::max(0.0, book.count - held_step_count(deduct, step)), step);
    }

    static double difference(double before, double deduct, double step) noexcept {
        return difference(before, deduct, BookSteps::single(before, step));
    }

    static double sum(double first, double second, double step) noexcept {
        return count_pair(first, second, step)
            ? step_units(held_step_count(first, step) + held_step_count(second, step), step)
            : first + second;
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
    StepBalance balance(request.units, book.step());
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
        StepBalance balance(units, book.step());
        if (balance.counted()) {
            balance.take(std::abs(signed_position), book.count, units, close);
            open = std::copysign(StepBalance::uncharged(units, close), request.signed_units);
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
        if (!finite(unit_margin) || !(unit_margin > 0.0) || !finite(held) || !held || !finite(equity))
            return 0.0;
        const double required = std::abs(held) * mark * point_value * fx * rate;
        const double shortfall = margin_shortfall(required, equity);
        if (!(shortfall > 0.0)) return 0.0;
        const double restore = shortfall / unit_margin;
        // An overflowing restore stays unbounded until capped by the book.
        if (!quantity_step || !finite(restore)) return multiple * restore;
        const double steps = margin_steps(restore, *quantity_step, multiple);
        return step_units(steps, *quantity_step);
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
