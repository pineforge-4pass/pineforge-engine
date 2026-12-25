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
#include <type_traits>
#include <variant>

namespace pineforge {
enum class CommissionType { PERCENT = 0, CASH_PER_ORDER = 1, CASH_PER_CONTRACT = 2 };
}

namespace pineforge::order_action {

// A borrowed counter for one thread. No order or book owns a sample.
struct TradeWork {
    std::uint64_t quotients = 0, replacements = 0, texts = 0;
    std::uint64_t member_rows = 0; // read to find the members of a group
    std::uint64_t lookups = 0, indexed = 0; // tickets a cancel looked up, orders put on their tick
    // A lot counted at a price, one whose size and fee are worked out, one added
    // up again with the others, and a row of the projected book read, written or moved.
    std::uint64_t lot_looks = 0, lot_sizes = 0, lot_sums = 0, played_rows = 0;
    std::uint64_t marks = 0, rounds = 0; // prices put on their tick, rounds opened
    std::uint64_t round_rows = 0; // rows of a round's lists that had their turn
    std::uint64_t queue_rows = 0; // waiting orders gone over to find those with a turn at a price
    std::uint64_t close_prices = 0; // times a close got its price on the side of its lots
    std::uint64_t fees = 0; // times an account worked out the fee of a whole fill
    std::uint64_t fee_sizes = 0; // times it worked out the size of the fill for that
    std::uint64_t balances = 0; // times it worked out what it is worth with its open lots
    std::uint64_t extremes = 0; // cuts whose best and worst result an account worked out
    std::uint64_t wide_units = 0; // counts turned into units in whole numbers of 128 bits
    std::uint64_t quotes = 0; // times the lots of an order were named before it traded
    std::uint64_t row_text_writes = 0; // times the text that closed rows waited with went to its file
    std::uint64_t counts = 0; // sizes counted in steps
    std::uint64_t shares = 0; // fees divided by the units of their order
    std::uint64_t lot_counts = 0; // lots counted into the sum of a book
    std::uint64_t step_counts = 0; // lots counted in the step that their run declares
    std::uint64_t lot_rows = 0; // lots put into the table that finds them by their opening
    std::uint64_t row_writes = 0; // times closed rows went to their files
    std::uint64_t asked = 0; // lots, calls, ended calls and the orders of a name gone over
    std::uint64_t rechecked = 0; // repeated calls that asked each lot whether its exit stands
    std::uint64_t listed = 0; // rows of the host's list of open lots gone over
    std::uint64_t queued = 0; // waiting orders gone over to find the one with a ticket
    std::uint64_t group_names = 0; // times the name of a group was looked for in their table
    std::uint64_t ranked = 0; // lots put in the order of the table of names
    std::uint64_t leg_looks = 0; // accepted orders of exits looked up again in the book
    std::uint64_t moved_rows = 0, queue_moves = 0; // rows of lots or calls, and of the queue, that moved as others left
    std::uint64_t stages = 0; // times lots were read into rows for the settlement of a fill
    std::uint64_t scopes = 0; // times it was read which lots an order can take
    std::uint64_t scope_looks = 0; // lots held against what a close names
    std::uint64_t measures = 0; // orders whose size was worked out against the lots at their turn
    std::uint64_t limits = 0; // openings held against each limit of their run
    std::uint64_t loose_rows = 0; // sizes worked out in a row that came with no turn
    std::uint64_t sale_prices = 0; // looks of an account that needed the price of a sale
    std::uint64_t fill_texts = 0; // fills that took a copy of their order's label and comment
    std::uint64_t exit_rows = 0; // exits gone over to find those that have a turn at a price
    std::uint64_t exits_made = 0; // times an exit was made anew from its legs
    std::uint64_t trail_looks = 0; // times a trail was asked whether a price moves it
    std::uint64_t spent_rows = 0; // lots come to while the units of an order were spent
    // Rows that walks of the whole waiting book have come to, and waiting
    // closes that a fill has asked whether their lot is gone.
    std::uint64_t book_rows = 0, close_looks = 0;
    // Orders of the machine's queue gone over for closes that have their lots to meet, and
    // behind a fill for those whose last lot is gone.
    std::uint64_t closes_sought = 0;
    // Times one of the values a run has for whoever asks was moved: its extremes and
    // its counts of won, lost and even trades.
    std::uint64_t running_values = 0;
    std::uint64_t lot_values = 0; // times the best and the worst of an open lot were worked out
    std::uint64_t curve_rows = 0; // points of the curve that were put into its list
    // Events made in the journal, and read back from it; times its window had rows to let
    // go, and times the run took over what the journal has added up.
    std::uint64_t events_made = 0, events_read = 0, windows_closed = 0, sums_taken = 0;
    std::uint64_t journal_steps = 0; // changes the journal has finished, each with all its events
    std::uint64_t order_searches = 0; // orders that such a change had to search for by their handle
    std::uint64_t points = 0; // prices of a bar behind its opening that were made a point
    std::uint64_t whole_questions = 0; // bars held against each order and all the money, to go by with others
    std::uint64_t word_looks = 0; // orders, exits, notes and texts gone over to free unused words
    std::uint64_t inputs = 0; // inputs that went into the script's bar with others
    std::uint64_t order_bars = 0; // bars that went by with others and had orders alone in their call
    std::uint64_t turns_sought = 0; // orders of a call sought among those about to have their turn
    std::uint64_t unheard_bars = 0; // bars on whose way something could trade and nobody could be called
    inline static thread_local TradeWork* active = nullptr;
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

    __extension__ typedef unsigned __int128 Wide;
    static constexpr std::uint64_t tens[] = {
        1, 10, 100, 1000, 10000, 100000, 1000000, 10000000, 100000000, 1000000000,
        10000000000, 100000000000, 1000000000000, 10000000000000, 100000000000000,
        1000000000000000, 10000000000000000, 100000000000000000, 1000000000000000000,
        10000000000000000000ULL
    };

public:
    // Append up to nineteen zeros before each division, so an ordinary
    // amount takes one. No product needs more than 128 bits.
    template<class Count>
    constexpr std::optional<Count> whole(const SizeDecimal& grid, double* overflow = nullptr,
                                         double* covering = nullptr) const noexcept {
        constexpr auto maximum = static_cast<std::uint64_t>(std::numeric_limits<Count>::max());
        int zeros = power - grid.power;
        const auto dividend = zeros >= 0 ? digits : zeros > -20 ? digits / tens[-zeros] : 0;
        std::uint64_t count = 0;
        auto remainder = dividend;
        do {
            const int block = std::clamp(zeros, 0, 19);
            const Wide next = Wide{remainder} * tens[block];
            const Wide part = next >> 64 ? next / grid.digits
                                         : static_cast<std::uint64_t>(next) / grid.digits;
            const Wide total = Wide{count} * tens[block] + part;
            if (total > maximum) {
                if (overflow) finish_quotient(dividend, grid, *overflow);
                return std::nullopt;
            }
            count = static_cast<std::uint64_t>(total);
            remainder = static_cast<std::uint64_t>(next - part * grid.digits);
            zeros -= block;
        } while (zeros > 0);
        // A shortest decimal has no trailing zero. Cutting any of its
        // digits leaves a fraction even if the remaining digits divide evenly.
        if (covering) *covering = static_cast<double>(count + (power < grid.power || remainder));
        return static_cast<Count>(count);
    }

private:
    // Only an oversized order needs a floating quotient. Append all of
    // its digits before the one conversion.
    void finish_quotient(std::uint64_t dividend, const SizeDecimal& grid,
                         double& overflow) const noexcept {
        if (TradeWork::active) ++TradeWork::active->quotients;
        char text[634];
        auto end = std::to_chars(text, text + sizeof text, dividend / grid.digits).ptr;
        auto remainder = dividend % grid.digits;
        for (int p = grid.power; p < power; ++p) {
            remainder *= 10;
            *end++ = static_cast<char>('0' + remainder / grid.digits);
            remainder %= grid.digits;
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

// Powers through 10^22 are exact.
inline constexpr std::array powers{
    1.0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11,
    1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22
};

// std::round worked out in place: halves go away from zero, whatever the
// rounding mode. From 2^52 on every double is whole.
inline double nearest_whole(double value) noexcept {
    const double size = std::abs(value);
    if (!(size < 0x1p52)) return value;
    const double whole = static_cast<double>(static_cast<std::int64_t>(size));
    return std::copysign(size - whole >= 0.5 ? whole + 1 : whole, value);
}

// From a number to the next double above it.
inline double gap_above(double value) noexcept {
    std::uint64_t word;
    std::memcpy(&word, &value, sizeof word);
    const std::uint64_t exponent = word >> 52;
    // The gap is the number's leading bit over 2^52. Ask the library where
    // that is no ordinary double, below zero, and for the largest numbers,
    // whose next one can be infinite.
    if (exponent - 53 > 1992)
        return std::nextafter(value, std::numeric_limits<double>::infinity()) - value;
    word = (exponent - 52) << 52;
    std::memcpy(&value, &word, sizeof value);
    return value;
}

} // namespace money_detail

inline SizeDecimal::SizeDecimal(double value) noexcept
    : SizeDecimal(money_detail::sizes.get({value}, [value] { return split(value); })) {}

inline double rounded_money(double value, double digits = 10) noexcept {
    const double amount = std::abs(value);
    if (!(amount < 0x1p52) || value == 0.0 || !(digits < 17)) return value;
    const int precision = static_cast<int>(std::max(-1.0, digits));

    // With at most fourteen digits the spacing of doubles is less than a
    // tenth of the rounding step.
    if (precision > 0 && precision <= 14) {
        using money_detail::powers;
        const double first = powers[static_cast<std::size_t>(precision - 1)];
        if (amount >= first) return std::round(value);
        // Take the first scale at which the amount has all of its digits,
        // starting from a single unit. These comparisons are mostly foreseen,
        // so the division below doesn't wait for them.
        auto scale = static_cast<std::size_t>(precision - 1);
        double scaled = amount * powers[scale];
        if (scaled < first) {
            while (++scale < powers.size() && (scaled = amount * powers[scale]) < first) {}
        } else {
            for (double less; (less = amount * powers[scale - 1]) >= first; --scale) scaled = less;
        }
        if (scale < powers.size()) {
            const double factor = powers[scale];
            // Away from a half the nearest whole number is the cut. In another
            // rounding mode this sum can give the farther one.
            double units = (scaled + 0x1p52) - 0x1p52;
            // The product is off by at most one part in 2^52. So close to the
            // half, compare in the original units: if the decimal half reads
            // back as this double, it is the shortest decimal at the cut.
            if (0.5 - std::abs(scaled - units) <= scaled * 0x1p-50) {
                units = static_cast<double>(static_cast<std::int64_t>(scaled));
                if (amount >= (units + 0.5) / factor) units += 1;
            }
            return std::copysign(units / factor, value);
        }
    }
    return money_detail::amounts.get({value, digits, static_cast<double>(std::fegetround())},
        [=] { return std::copysign(money_detail::rounded_fraction(amount, precision), value); });
}

// How a run works with its money and its sizes.
enum class Arithmetic : std::uint8_t {
    Plain,     // No money is rounded. A size is the double next to its decimal.
    TenDigits, // Money is rounded to ten significant digits, never coarser than one unit of it.
               // A size is its count times 0.00000001.
};

inline double rounded_by(double value, Arithmetic how) noexcept {
    return how == Arithmetic::Plain ? value : rounded_money(value);
}

// A rounded percentage fee first prices one unit in account currency, a plain
// one is a part of the whole value. A fee in percent or per unit is booked
// here, for the whole order. A fixed fee per order counts as it is declared;
// only the share of each lot is rounded. Adding zero clears the minus sign of
// a zero fee when the units or the price are below zero.
inline double fill_commission(CommissionType kind, double value, double price, double point_value,
                              double rate, double units,
                              Arithmetic how = Arithmetic::TenDigits) noexcept {
    switch (kind) {
    case CommissionType::PERCENT: {
        if (how == Arithmetic::Plain) return price * units * point_value * rate * (value / 100.0) + 0.0;
        const double each = price * point_value * rate * (value / 100.0);
        if (each == 0.0) return each * units + 0.0; // nothing to round
        return rounded_money(rounded_money(each) * units) + 0.0;
    }
    case CommissionType::CASH_PER_ORDER: return value;
    case CommissionType::CASH_PER_CONTRACT: return rounded_by(units * value, how) + 0.0;
    }
    // Internal fallback: no visible output.
    return std::numeric_limits<double>::quiet_NaN();
}

// Divide quantities as whole counts of 0.00000001 units.
inline constexpr double quantity_unit = 0.00000001;
inline constexpr std::int64_t counts_in_unit = 100'000'000;

// A step travels with its shortest decimal and with what its counts read as.
// The unit grids are exact constants; leave an invalid declaration for the
// caller to diagnose.
class SizeStep {
    double value_;
    SizeDecimal decimal_;
    double smallest_;
    Arithmetic how_;

    static constexpr double whole_units(const SizeDecimal& step) noexcept {
        return step.digits && step.power >= -8 && step.power <= 14
            ? static_cast<double>(step.digits) * money_detail::powers[static_cast<std::size_t>(step.power + 8)]
            : std::numeric_limits<double>::infinity();
    }

public:
    constexpr SizeStep(double value = 0, Arithmetic how = Arithmetic::TenDigits) noexcept
        : value_(value),
          decimal_(value == 1 ? SizeDecimal{1, 0}
                 : value == quantity_unit ? SizeDecimal{1, -8}
                 : value > 0 && std::isfinite(value) ? SizeDecimal(value) : SizeDecimal{0, 0}),
          smallest_(whole_units(decimal_)),
          how_(how) {}

    constexpr operator double() const noexcept { return value_; }
    const SizeDecimal& decimal() const noexcept { return decimal_; }
    // How many units of 1e-8 it is, or infinity where that is no whole number.
    double smallest() const noexcept { return smallest_; }
    constexpr Arithmetic arithmetic() const noexcept { return how_; }
};

// A finite native size can overflow when divided by 1e-8. Count in blocks
// of 2^27 units (a block is larger than one), rounding only the remainder.
// The common binary scale cancels exactly in the ratio of two counts.
inline constexpr double quantity_block = 0x1p27;

inline double scaled_quantity_count(double size) noexcept {
    // A power-of-two scale moves the binary point without moving a tie.
    // Keep the block split where the unscaled count could overflow.
    if (std::abs(size) <= 0x1p990)
        return money_detail::nearest_whole(size / quantity_unit) / quantity_block;
    double blocks;
    const double tail = std::modf(size / (quantity_block * quantity_unit), &blocks);
    return blocks + std::round(tail * quantity_block) / quantity_block;
}

// Keep both operands: dividing the fee first can move a share off a decimal tie.
struct CommissionBasis {
    double amount = 0.0;
    double count = 0.0;
    // The amount is rounded already, so rounding it again gives it back.
    bool rounded = false;
    Arithmetic how = Arithmetic::TenDigits; // of its shares
    // The size that pays all of a booked amount. It equals no number where nobody has said it.
    double whole_size = std::numeric_limits<double>::quiet_NaN();

    // A fee as it is booked, and the size it is for, with the count of that size. A size
    // too small to be counted pays nothing, and one too big has no share, so neither pays
    // all of it.
    static CommissionBasis booked(double fee, double size, double units, Arithmetic how) noexcept {
        CommissionBasis basis{fee, units, true, how};
        if (units != 0.0 && std::isfinite(units)) basis.whole_size = size;
        return basis;
    }

    // Both counts use the same binary scale, even below one quantity unit.
    // An order of units below zero counts them so, and its lots add up to it.
    double whole() const noexcept {
        constexpr double least = 1.0 / quantity_block;
        return count < 0 ? std::min(-least, count) : std::max(least, count);
    }

    // Units on the other side of zero than their order's pay a negative part of the fee. A fee
    // of zero has no sign to turn: it is its own share.
    double share_of(double part) const noexcept {
        return amount == 0 && std::isfinite(part) ? amount : rounded_by(part * amount, how);
    }

    double share_for_count(double units) const noexcept {
        count_work(&TradeWork::shares);
        const double part = units / whole();
        if (rounded && part == 1) return amount;
        return share_of(part);
    }

    // Each lot gets a share of the order. For an opening this share and its
    // original count are the basis for its cuts, see behind_cut(). A share that is not
    // rounded goes by the sizes: the quotient of their counts can end in
    // another last bit. The whole keeps the amount. Most orders are one lot, and
    // most lots close whole: nothing is divided then, and nothing is called.
    [[gnu::always_inline]] CommissionBasis portion(double size) const noexcept {
        return size == whole_size ? *this : divided(size);
    }

    // The share of a size that doesn't pay all of it.
    [[gnu::noinline]] CommissionBasis divided(double size) const noexcept {
        const double units = scaled_quantity_count(size);
        if (how != Arithmetic::Plain || units == count)
            return booked(share_for_count(units), size, units, how);
        count_work(&TradeWork::shares);
        return booked(share_of(size / (whole() * quantity_block / counts_in_unit)), size, units, how);
    }

    // What the rest of a lot bears behind a cut that has taken this share. In ten digits every
    // cut goes by the fee and the size of the opening. Otherwise the rest keeps what is left,
    // and the next cut takes its part of that.
    CommissionBasis behind_cut(double share, double rest) const noexcept {
        return how == Arithmetic::Plain ? booked(amount - share, rest, scaled_quantity_count(rest), how) : *this;
    }
};

inline CommissionBasis commission_basis(double whole, double all,
                                        Arithmetic how = Arithmetic::TenDigits) noexcept {
    return {whole, scaled_quantity_count(all), false, how};
}

inline double commission_share(CommissionBasis basis, double part) noexcept {
    // Even a one-unit denominator gives a finite ratio in this range.
    // A fee of zero is its own share, on either side of zero.
    if (basis.amount == 0.0 && std::abs(part) <= 0x1p990)
        return basis.amount;
    // No units pay nothing. The sign is that of the division.
    if (part == 0.0) return (basis.count < 0 ? -part : part) * basis.amount;
    return basis.portion(part).amount;
}

// The fee of one order, shared out among the lots that it closes, in their order, and behind them the
// one that it opens. In ten digits a share goes by the size alone, and nobody takes what is left over.
// Otherwise each lot takes its part of one sum by size, and the last one what is left of it, so the
// shares add up to that sum.
struct OrderFee {
    const CommissionBasis& ticket;
    // The sizes of these lots, the opened one first, added up as doubles. 1.16.0 divided by this sum,
    // and it can end in another last bit than the decimal that the ticket counts.
    double units;
    double sum = ticket.amount, left = sum;

    double share(double size, bool last) noexcept {
        // No rounding turns a share around: it lies between nothing and what is left.
        const double part = last ? left
            : std::clamp(sum * (size / units), std::min(left, 0.0), std::max(left, 0.0));
        left -= part;
        return part;
    }
    CommissionBasis next(double size, bool last) noexcept {
        if (ticket.how != Arithmetic::Plain) return ticket.portion(size);
        return CommissionBasis::booked(share(size, last), size, scaled_quantity_count(size), ticket.how);
    }
};

// The sum that these lots share is what each of them would pay alone, added up in their order, as in
// 1.16.0. A fee that the program has `named` is a sum already. `closed(i)` is the size of the i-th
// lot that the order closes.
template<class Closed>
OrderFee order_fee(const CommissionBasis& ticket, bool named, CommissionType kind, double value, double price,
                   double point_value, double rate, double opening, std::size_t closes, Closed closed) {
    OrderFee order{ticket, opening};
    if (ticket.how != Arithmetic::Plain) return order;
    for (std::size_t i = 0; i < closes; ++i) order.units += closed(i);
    if (named) return order;
    OrderFee alone = order;
    order.sum = 0;
    const std::size_t lots = closes + (opening != 0);
    for (std::size_t i = 0; i < lots; ++i) {
        const double size = i < closes ? closed(i) : opening;
        order.sum += kind == CommissionType::CASH_PER_ORDER ? alone.share(size, i + 1 == lots)
            : fill_commission(kind, value, price, point_value, rate, size, ticket.how);
    }
    order.left = order.sum;
    return order;
}

// Two rounded fees leave the result one by one. Plain ones are one sum, the
// one that the trade shows as its fee.
inline double after_fees(double gross, double entry, double exit,
                         Arithmetic how = Arithmetic::TenDigits) noexcept {
    return how == Arithmetic::Plain ? gross - (entry + exit) : gross - entry - exit;
}

// What some units of a trade return, in percent of what they cost with their
// opening fee. Of what they have won the fee of the exit goes first, then that
// of the entry. Units below zero cost what as many above it do (recorded).
inline double trade_return_percent(double entry, double exit, double units, bool is_long,
                                   double entry_fee, double exit_fee, double point_value,
                                   double fx, double missing) noexcept {
    const double opened = entry * units * point_value * fx;
    const double closed = exit * units * point_value * fx;
    const double won = is_long ? closed - opened : opened - closed;
    const double cost = (units < 0 ? -opened : opened) + entry_fee;
    return cost == 0.0 ? missing : (won - exit_fee - entry_fee) / cost * 100.0 + 0.0;
}

struct Reduce { double units; };

// Excursions are never below zero, except for units below zero, which turn the sign
// (recorded). The opening fee was paid before either extreme; the closing fee belongs only
// to the realized result. `gain` and `loss` are those of one unit. The result is worked out
// for `each` units, which bear `fee`, and taken as many `times` as the trade holds them. The
// size of `each` decides on which side of a half the last digit falls. Adding zero clears the
// minus sign that units below zero leave on a zero.
inline double runup_after_fee(double gain, double fee, double times,
                              Arithmetic how = Arithmetic::TenDigits, double each = 1) noexcept {
    return rounded_by(std::max(gain * each - fee, 0.0) * times, how) + 0.0;
}

inline double drawdown_after_fee(double loss, double fee, double times,
                                 Arithmetic how = Arithmetic::TenDigits, double each = 1) noexcept {
    return rounded_by(std::max(loss * each + fee, 0.0) * times, how) + 0.0;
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

inline bool finite(double value) noexcept { return std::isfinite(value); }

// Round half up to ten significant digits, never coarser than one currency unit.
inline double money_round(double value) noexcept {
    return rounded_money(value);
}

// Round the money, then take the per-order fee off it. Nothing is rounded after that.
inline double budget_after_fee(double budget, double fee_per_order) noexcept {
    return money_round(budget) - fee_per_order;
}

// What one unit costs before fees.
inline double sizing_unit_value(double price, double point_value, double fx) noexcept {
    return price * point_value * fx;
}

// The cost before fees is kept separately for conversion checks.
struct UnitCost {
    double bare;
    double total;

    double units(double budget) const noexcept { return bare == 0.0 ? 0.0 : budget / total; }
};

// Build both prices from one half-up tick index. Adding a floating-point
// price offset to the mark can put the quote on the wrong side of a tie.
struct TickQuote {
    double mark, slipped;
};

inline double tick_index(double value, double tick) noexcept {
    // Without a tick, prices themselves are the comparison coordinates.
    return tick == 0.0 ? value : std::floor(value / tick + 0.5);
}

// The tick on which a price of the chart counts. The price goes to its nearest unit first, a half
// away from zero, and that unit to its nearest tick, a half up. Without a unit it goes to its
// tick at once, a half up.
inline double print_index(double price, double tick, double unit) noexcept {
    if (!(unit > 0.0 && unit <= tick)) return tick_index(price, tick);
    const double units = money_detail::nearest_whole(price / unit) + 0.0; // clears the minus sign of a zero
    return unit == tick ? units : std::floor(units / money_detail::nearest_whole(tick / unit) + 0.5);
}

// The farthest that a price of the chart lies from its tick.
inline double print_reach(double tick, double unit) noexcept {
    return (unit > 0.0 && unit < tick ? tick + unit : tick) / 2;
}

// The price a tick index stands for; the inverse of tick_index. The chart counts a price in its
// units, so with a unit a tick of several is written as they are: 2,001 ticks of 0.05 are 10,005
// times 0.01. The two products can differ in the last bit.
inline double tick_price(double index, double tick, double unit = 0.0) noexcept {
    if (tick == 0.0) return index;
    return unit > 0.0 && unit < tick ? index * money_detail::nearest_whole(tick / unit) * unit : index * tick;
}

// A buy needs a lower tick, a sale a higher one. Equality is enough.
inline double limit_tick(double level, double direction, double depth) noexcept {
    return level - direction * depth;
}

// Mark-only callers can discard the slipped price, including its addition. The unit is the
// price step that the symbol declares, 0 if it declares none.
[[gnu::always_inline]] inline TickQuote nearest_tick(double value, double tick, double signed_slippage,
                                                     double unit = 0.0) noexcept {
    if (!finite(value) || !finite(tick) || !(tick > 0.0)) return {value, value};
    const double ticks = print_index(value, tick, unit);
    return {tick_price(ticks, tick, unit), tick_price(ticks + signed_slippage, tick, unit)};
}

// Openings and margin calls use the same price limit. The quantity has already
// been chosen; a step cannot change either money round. A limit below zero is
// none, so a price above zero passes as well.
inline double opening_price_limit(double funds, double units, double rate,
                                  Arithmetic how = Arithmetic::TenDigits) noexcept {
    const double limit = rounded_by(rounded_by(funds / rate, how) / units, how);
    return limit < 0.0 ? std::numeric_limits<double>::infinity() : limit;
}

// The book and an order can spell the same number of steps differently.
// Count before comparing them. The caller supplies the declared step.
inline double held_step_count(double units, double step) noexcept {
    return money_detail::nearest_whole(std::abs(units) / step);
}

inline double asked_step_count(double units, const SizeStep& step, double* covering = nullptr) noexcept;
inline std::optional<std::int64_t> grid_count(double q, double step) noexcept;

// Cut the decimal restore just like a requested size, before multiplying.
inline double shortfall_steps(double restore, const SizeStep& step, double multiple,
                              double* covering = nullptr) noexcept {
    const double count = asked_step_count(restore, step, covering);
    // Beyond the signed book count every representable quotient is already
    // whole. Keep the amount until the order is limited to the holding.
    return multiple * (std::isfinite(count) ? count : restore / step);
}

// Multiply the whole steps, but cover any fraction left over. A shortage below
// one step calls for one whole unit, and for all that is held where a step is
// larger than that. Without whole_unit the multiple of the shortage is cut to
// whole steps. That can be none.
inline double margin_steps(double restore, const SizeStep& step, double multiple,
                           bool whole_unit = true) noexcept {
    if (!whole_unit) {
        const double units = std::abs(restore * multiple);
        if (!std::isfinite(units)) return units;
        // A size on the grid keeps its count, even one last bit short of it.
        const auto count = grid_count(units, step);
        return count ? static_cast<double>(*count) : asked_step_count(units, step);
    }
    double covering = 0.0;
    const double steps = shortfall_steps(restore, step, multiple, &covering);
    // The caller limits a count without an end to what is held.
    if (steps == 0.0) return step > 1.0 ? std::numeric_limits<double>::infinity()
                                        : std::max(1.0, held_step_count(1.0, step));
    return std::max(steps, covering);
}

// How far apart may two numbers lie that would be the same without rounding? Four last bits of
// the larger one. A rounding moves the number it makes by half of a last bit at most, and a
// rounded factor or divisor moves the result by less than one. The product or quotient of two
// written numbers has two of those and is rounded itself. A count times the step has one, and
// is rounded, too. Together that is less than 2 + 1/2 + 1 + 1/2. A longer way to a number, or
// the difference of two large ones, can end farther away.
inline double last_bits(double larger) noexcept { return 4 * money_detail::gap_above(larger); }

// The whole steps of a size on the grid, zero for any other. The same
// binary64 grid test governs submission and the cut at settlement.
inline double steps_on_grid(double q, double step) noexcept {
    if (!std::isfinite(q) || !std::isfinite(step) || step <= 0.0) return 0;
    const double abs_q = std::abs(q);
    const double n = held_step_count(abs_q, step);
    if (!std::isfinite(n) || n < 1.0 || n > 0x1p53) return 0;
    const double g = n * step;
    if (!std::isfinite(g)) return 0;
    const double err = std::abs(abs_q - g);
    const double span = std::max(abs_q, std::abs(g));
    const double ulp_bound = last_bits(span);
    const double half_step = step / 2.0;
    if (!std::isfinite(err) || !std::isfinite(ulp_bound) || !std::isfinite(half_step))
        return 0;
    return err <= ulp_bound && err < half_step ? n : 0;
}

inline bool on_quantity_grid(double q, double step) noexcept { return steps_on_grid(q, step) != 0; }

inline constexpr std::int64_t max_exact_steps = std::int64_t{1} << 53;

// So many 0.00000001 as the double next to their decimal, or so many of a larger
// part, a power of ten of which make one unit. Up to 2^53 a double holds the count,
// and one division gives it. Past that the whole units are so large that what the
// rest loses in its own division never moves the sum.
template<class Count>
double decimal_units(Count count, std::int64_t parts = counts_in_unit) noexcept {
    const auto unit = static_cast<double>(parts);
    if (count > max_exact_steps || count < -max_exact_steps)
        return static_cast<double>(count / parts) + static_cast<double>(count % parts) / unit;
    return static_cast<double>(count) / unit;
}

// The product of two whole numbers of 64 bits.
__extension__ typedef __int128 WholeProduct;

// So many steps of one size in steps of another, to the nearest whole number, a half away
// from zero. It comes from whole numbers, so every machine has the same answer: a double
// with a fraction is one of them over a power of two. Without a value the way there needs
// more digits than any count of a book has.
inline std::optional<WholeProduct> steps_in(double count, const SizeDecimal& from,
                                            const SizeDecimal& to) noexcept {
    // Up to here there is room for one more digit.
    constexpr auto room = WholeProduct{1} << 123;
    double size = std::abs(count);
    if (!(size < 0x1p123)) return std::nullopt;
    WholeProduct parts = to.digits;
    for (; size != std::floor(size); size *= 2) {
        if (parts > room) return 0; // far below one step
        parts *= 2;
    }
    auto whole = static_cast<WholeProduct>(size);
    if (!whole) return 0;
    if (whole > room / from.digits) return std::nullopt;
    whole *= from.digits;
    for (int p = to.power; p < from.power; ++p) {
        if (whole > room) return std::nullopt;
        whole *= 10;
    }
    for (int p = from.power; p < to.power; ++p) {
        if (parts > room) return 0;
        parts *= 10;
    }
    whole = (whole + parts / 2) / parts;
    return count < 0 ? -whole : whole;
}

// Report to the nearest 1e-8 unit, decimal halves going up. The
// book itself spends the original count of declared steps.
template<class Count>
[[gnu::noinline]] double wide_step_units(Count count, const SizeStep& step) noexcept {
    const auto& scale = step.decimal();
    if (!scale.digits || !count) return 0; // a step that is none has no digits
    const bool plain = step.arithmetic() == Arithmetic::Plain;
    const double steps = static_cast<double>(count);
    // A double would not hold every large count. A whole number has its decimal, and the
    // double next to it is the size that a program named for so many steps.
    if constexpr (std::is_integral_v<Count>)
        if (scale.power >= -8 && scale.power <= 22) {
            const auto ten = money_detail::powers[static_cast<std::size_t>(std::abs(scale.power))];
            const auto whole = WholeProduct{count} * scale.digits;
            return scale.power < 0 ? decimal_units(whole, static_cast<std::int64_t>(ten))
                                   : static_cast<double>(whole) * ten;
        }
    if (TradeWork::active) ++TradeWork::active->wide_units;
    const auto whole = steps_in(steps, scale, {1, -8});
    if (!whole) return steps * step;
    const auto counted = static_cast<std::int64_t>(*whole);
    if (plain && counted == *whole) return decimal_units(counted);
    const double smallest = std::copysign(static_cast<double>(*whole), steps); // also of a zero
    return plain ? smallest / counts_in_unit : smallest * quantity_unit;
}

// Whole steps of whole 1e-8 units have no fraction to round, and every
// product below 2^53 is exact in binary64. A count or a step past that
// has its product past it too. Past it a count that comes as a double goes by
// whole numbers of 128 bits. The product stands in the caller.
template<class Count>
[[gnu::always_inline]] inline double step_units(Count count, const SizeStep& step) noexcept {
    if constexpr (std::is_integral_v<Count>) {
        // A fill that only opens closes nothing, and one that only closes opens nothing.
        if (!count) return 0;
        const double units = static_cast<double>(count) * step.smallest();
        if (std::abs(units) < 0x1p53)
            return step.arithmetic() == Arithmetic::Plain ? units / counts_in_unit : units * quantity_unit;
    } else if (std::abs(count * step.smallest()) < 0x1p53
               && static_cast<double>(static_cast<std::int64_t>(count)) == count) {
        return step_units(static_cast<std::int64_t>(count), step);
    }
    return wide_step_units(count, step);
}

inline std::optional<std::int64_t> grid_count(double q, double step) noexcept {
    const double count = steps_on_grid(q, step);
    if (count == 0) return std::nullopt;
    return static_cast<std::int64_t>(count);
}

// The same for a step that says what its counts read as: on its grid lies every
// size that reads as a count, however large.
inline double steps_on_grid(double q, const SizeStep& step) noexcept;

inline bool on_quantity_grid(double q, const SizeStep& step) noexcept {
    return steps_on_grid(q, step) != 0;
}

inline std::optional<std::int64_t> grid_count(double q, const SizeStep& step) noexcept {
    const double count = steps_on_grid(q, step);
    if (count == 0) return std::nullopt;
    return static_cast<std::int64_t>(count);
}

// Is this a whole number of steps, as far as a double can tell? Past 2^53 steps
// the doubles stand more than a step apart, so none lies between two.
inline bool whole_in(double q, const SizeStep& step) noexcept {
    return on_quantity_grid(q, step)
        || (step > 0.0 && std::isfinite(q) && held_step_count(std::abs(q), step) > max_exact_steps);
}

// Is a size less than another (-1), the same (0) or more (1)? A program can work out a size
// in another way than the book counts it. So two sizes are the same when they are less than
// one unit of 0.00000001 apart, or less than four last bits of the larger one. What is less
// than one unit is none here, as in the book.
inline int compare_quantity(double left, double right) noexcept {
    // Equal numbers have equal counts.
    if (left == right) return 0;
    const auto units = [](double& size) {
        auto count = grid_count(size, quantity_unit);
        if (!count && std::abs(size) < quantity_unit) {
            size = 0;
            count = 0;
        }
        return count;
    };
    const auto a = units(left);
    const auto b = units(right);
    // Two whole counts are told apart by these: as doubles they can lie a little closer.
    const double apart = a && b ? static_cast<double>(*a - *b) : (left - right) / quantity_unit;
    const double span = std::max(std::abs(left), std::abs(right));
    const double least = std::max(1.0, last_bits(span) / quantity_unit);
    return (apart >= least) - (apart <= -least);
}

// A book has a step count only if every lot has one.
struct BookSteps {
    SizeStep grid;
    double count = 0.0;
    std::size_t fractional = 0;

    double step() const noexcept { return fractional == 0 ? static_cast<double>(grid) : 0.0; }

    static BookSteps single(double units, const SizeStep& step) noexcept {
        if (!(step > 0.0)) return {};
        const double whole = steps_on_grid(units, step);
        return {step, whole, whole == 0};
    }

    void add(double units) noexcept {
        if (!(grid > 0.0)) return; // without a step there is nothing to count
        count_work(&TradeWork::step_counts);
        const auto lot = single(units, grid);
        if (count <= max_exact_steps) {
            const auto total = static_cast<std::int64_t>(count) + static_cast<std::int64_t>(lot.count);
            count = total > max_exact_steps ? std::numeric_limits<double>::infinity()
                                            : static_cast<double>(total);
        }
        fractional += lot.fractional;
    }

    // A whole book is published from its count, not a sum of printed sizes.
    double units(double sum) const noexcept {
        return step() > 0 && std::isfinite(count) ? std::copysign(step_units(count, grid), sum) : sum;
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

// From about 2^51 steps on, the double next to a count's decimal can stand half a
// step beside the product of count and step, too far for the test of a bare step.
inline double steps_on_grid(double q, const SizeStep& step) noexcept {
    const double size = std::abs(q);
    if (step.arithmetic() == Arithmetic::Plain && size >= step * 0x1p51) {
        const auto whole = whole_steps(size, step);
        if (whole && *whole > 0 && *whole <= max_exact_steps && step_units(*whole, step) == size)
            return static_cast<double>(*whole);
    }
    return steps_on_grid(q, static_cast<double>(step));
}

inline double asked_step_count(double units, const SizeStep& step, double* covering) noexcept {
    const auto count = whole_steps(units, step, covering);
    return count ? static_cast<double>(*count) : std::numeric_limits<double>::infinity();
}

// The whole steps in `part` out of `whole` of a count of steps, exactly as the two
// doubles have it. The one for 33.3 lies a little below 33.3, so 33.3 out of 100 of
// 10,000 steps is 3,329. It comes from whole numbers, so every machine has the same
// answer. Without a value the share has more steps than a book counts.
inline std::optional<std::int64_t> share_steps(std::int64_t steps, double part, double whole) noexcept {
    if (steps <= 0 || !(part > 0)) return 0;
    if (!std::isfinite(part)) return std::nullopt;
    // Each double is a whole number of 53 bits times a power of two.
    int up = 0, down = 0;
    const double share = std::frexp(part, &up), all = std::frexp(whole, &down);
    auto product = WholeProduct{steps} * static_cast<std::int64_t>(share * 0x1p53);
    for (; up > down; --up) {
        // Divided by 53 bits this is still more than a book counts.
        if (product >> 116) return std::nullopt;
        product *= 2;
    }
    const auto count = (product >> std::min(down - up, 127)) / static_cast<std::int64_t>(all * 0x1p53);
    if (count > std::numeric_limits<std::int64_t>::max()) return std::nullopt;
    return static_cast<std::int64_t>(count);
}

// Takes one size from another or adds two: in whole steps where both are on the grid, as they
// are where one is not.
struct StepBalance {
    // Both operands are order quantities here. An exact deduction must
    // never be rounded just because the other order is on the grid.
    static bool count_pair(double first, double second, const SizeStep& step) noexcept {
        return on_quantity_grid(first, step) && on_quantity_grid(second, step);
    }

    static double difference(double before, double deduct, const BookSteps& book) noexcept {
        const auto taken = book.fractional ? std::nullopt : grid_count(deduct, book.grid);
        if (!taken || !std::isfinite(book.count)) return before - deduct;
        return step_units(std::max<std::int64_t>(0, static_cast<std::int64_t>(book.count) - *taken), book.grid);
    }

    static double difference(double before, double deduct, const SizeStep& step) noexcept {
        return difference(before, deduct, BookSteps::single(before, step));
    }

    static double sum(double first, double second, const SizeStep& step) noexcept {
        const auto a = grid_count(first, step);
        const auto b = grid_count(second, step);
        if (!a || !b) return first + second;
        const auto total = *a + *b;
        // Past 2^53 steps a count is no longer exact. Add the quantities as
        // off the grid, as a book does once its count leaves that range
        // (BookSteps::add): an infinite total would refuse a finite fill.
        return total > max_exact_steps ? first + second : step_units(total, step);
    }
};

} // namespace pineforge::order_action
