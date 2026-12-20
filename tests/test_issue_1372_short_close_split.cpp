/*
 * test_issue_1372_short_close_split.cpp -- a reversal and a market close of
 * the held short wait at the same adverse open. The reversal fills first and
 * closes the short as one trade; the later close finds nothing to close, and
 * no margin call is taken at that open (#1372).
 *
 * T1: the short was opened by a reversal from a long.
 * T2: an earlier one-unit margin call came off the short.
 * T3i: the close placed before the reversal (control).
 * T3ii: the reversal alone (control).
 * T3iii: the short was opened from flat (the same step as T1).
 */

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

using namespace pineforge;

static int tests_passed = 0;
static int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

constexpr std::int64_t kEpoch = 946684800000LL;
constexpr std::int64_t kPeriod = 900000LL;

std::int64_t at(int index) { return kEpoch + index * kPeriod; }

constexpr double kPointValue = 8.0, kSignal = 128.0, kTick = 1.0 / 256.0;
constexpr double kCapital = (1024.0 + 0.75) * kSignal * kPointValue;
// The whole equity at the signal price buys this many contracts.
constexpr double kHeld = 1024.0;
// The reversal's own size stays margined through the open's bar.
constexpr double kLongQty = 512.0;
// The held short is short of margin here by less than one contract's margin.
constexpr double kCallOpen = kSignal + 16 * kTick;
// After one contract was called at kCallOpen, the rest is short of margin here.
constexpr double kSecondCallOpen = kSignal + 30 * kTick;

enum class Close { After, Before, None };

class SplitBook final : public source::PineStrategyHost {
public:
    SplitBook(Close close, bool from_long) : close_(close), from_long_(from_long) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(kTick);
        set_syminfo_pointvalue(kPointValue);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar& bar) override {
        if (bar.timestamp == at(0) && from_long_) strategy_entry("Seed", true, kNaN, kNaN, 1.0);
        if (bar.timestamp == at(1)) strategy_entry("Short", false);
        if (bar.timestamp != at(signal_bar_)) return;
        if (close_ == Close::Before) strategy_close("Short");
        strategy_entry("Long", true, kNaN, kNaN, kLongQty);
        if (close_ == Close::After) strategy_close("Short");
    }

    // One flat bar per level; the last one places the reversal, and the
    // next bar opens at `open`.
    void feed(const std::vector<double>& levels, double open) {
        std::vector<Bar> bars;
        for (const double level : levels)
            bars.push_back({level, level, level, level, 1.0, at(static_cast<int>(bars.size()))});
        signal_bar_ = static_cast<int>(bars.size()) - 1;
        bars.push_back({open, open + kTick, open - 2 * kTick, open - kTick, 1.0, at(signal_bar_ + 1)});
        run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        CHECK(last_error().empty());
    }

    double position() const { return signed_position_size(); }

    void expect_short(int i, double qty, int exit_bar, double exit_price, const char* exit_id) const {
        CHECK(i < trade_count());
        if (i >= trade_count()) return;
        const Trade t = get_trade(i);
        CHECK(!t.is_long);
        CHECK(t.entry_id == "Short");
        CHECK(t.qty == qty);
        CHECK(t.entry_time == at(2));
        CHECK(t.entry_price == kSignal);
        CHECK(t.exit_time == at(exit_bar));
        CHECK(t.exit_price == exit_price);
        CHECK(t.exit_id == exit_id);
    }

    void expect_seed() const {
        CHECK(trade_count() > 0);
        if (trade_count() == 0) return;
        const Trade t = get_trade(0);
        CHECK(t.is_long && t.entry_id == "Seed" && t.qty == 1.0);
        CHECK(t.exit_time == at(2) && t.exit_id == "Short");
    }

    bool call_at(int bar) const {
        for (int i = 0; i < trade_count(); ++i) {
            const Trade t = get_trade(i);
            if (t.exit_id == "Close position order" && t.exit_time == at(bar)) return true;
        }
        return false;
    }

private:
    Close close_;
    bool from_long_;
    int signal_bar_ = -1;
};

const std::vector<double> kFlat = {kSignal, kSignal, kSignal, kSignal};

void reversal_then_close() {
    // T1: the reversal fills first and closes the whole short as one trade.
    SplitBook book(Close::After, true);
    book.feed(kFlat, kCallOpen);
    CHECK(book.trade_count() == 2);
    book.expect_seed();
    book.expect_short(1, kHeld, 4, kCallOpen, "Long");
    CHECK(!book.call_at(4));
    CHECK(book.position() == kLongQty);
}

void earlier_call_then_reversal() {
    // T2: the earlier call stays; the reversal closes the rest as one trade.
    SplitBook book(Close::After, true);
    book.feed({kSignal, kSignal, kSignal, kCallOpen, kCallOpen}, kSecondCallOpen);
    CHECK(book.trade_count() == 3);
    book.expect_seed();
    book.expect_short(1, 1.0, 3, kCallOpen, "Close position order");
    book.expect_short(2, kHeld - 1.0, 5, kSecondCallOpen, "Long");
    CHECK(!book.call_at(5));
    CHECK(book.position() == kLongQty);
}

void close_then_reversal() {
    // T3i: a close placed first is unconditional; it fills first, whole,
    // and the entry opens from flat behind it.
    SplitBook book(Close::Before, true);
    book.feed(kFlat, kCallOpen);
    CHECK(book.trade_count() == 2);
    book.expect_seed();
    book.expect_short(1, kHeld, 4, kCallOpen, "Close entry(s) order Short");
    CHECK(!book.call_at(4));
    CHECK(book.position() == kLongQty);
}

void reversal_alone() {
    // T3ii: the lone reversal keeps its order.
    SplitBook book(Close::None, true);
    book.feed(kFlat, kCallOpen);
    CHECK(book.trade_count() == 2);
    book.expect_seed();
    book.expect_short(1, kHeld, 4, kCallOpen, "Long");
    CHECK(!book.call_at(4));
    CHECK(book.position() == kLongQty);
}

void from_flat_then_close() {
    // T3iii: how the short was opened does not matter.
    SplitBook book(Close::After, false);
    book.feed(kFlat, kCallOpen);
    CHECK(book.trade_count() == 1);
    book.expect_short(0, kHeld, 4, kCallOpen, "Long");
    CHECK(!book.call_at(4));
    CHECK(book.position() == kLongQty);
}

}  // namespace

int main() {
    std::printf("=== a reversal and a close of the held short at one open ===\n");
    std::printf("T1: reversal, then the close\n");
    reversal_then_close();
    std::printf("T2: an earlier call, then the reversal and the close\n");
    earlier_call_then_reversal();
    std::printf("T3i: the close placed before the reversal\n");
    close_then_reversal();
    std::printf("T3ii: the reversal alone\n");
    reversal_alone();
    std::printf("T3iii: the short opened from flat\n");
    from_flat_then_close();

    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed ? 1 : 0;
}
