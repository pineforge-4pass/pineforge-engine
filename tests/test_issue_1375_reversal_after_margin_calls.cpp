/*
 * test_issue_1375_reversal_after_margin_calls.cpp -- with
 * process_orders_on_close and pyramiding 0, a held short is reversed on one
 * bar by close(short); cancel(short's exit); entry(long, explicit qty);
 * exit(long's bracket). When the account cannot fund the long's own
 * quantity, the entry keeps its closing leg: the close fills first, so the
 * long opens with the short's held quantity (#1375).
 *
 * T5: two earlier margin calls; the long's own quantity is unaffordable.
 * T6: no margin call; an affordable long (control).
 * T7: an unaffordable explicit entry from flat (control).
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

constexpr double kCapital = 10000.0, kMarginPercent = 1.0;
// Ninety times the capital at one percent margin.
constexpr double kShortQty = 9000.0;
constexpr int kSignalBar = 9;

class ReverseBook final : public source::PineStrategyHost {
public:
    ReverseBook(double short_qty, double long_qty) : short_qty_(short_qty), long_qty_(long_qty) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 10.0;
        config.margin_long = config.margin_short = kMarginPercent;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.pyramiding = 0;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    double signal_position = kNaN, after_position = kNaN;

    void on_source_bar(const Bar& bar) override {
        if (bar.timestamp == at(0) && short_qty_ > 0.0) {
            strategy_entry("Short", false, kNaN, kNaN, short_qty_);
            strategy_exit("Bracket-Short", "Short", 50.0, 500.0);
        }
        if (bar.timestamp == at(kSignalBar + 1)) after_position = signed_position_size();
        if (bar.timestamp != at(kSignalBar)) return;
        signal_position = signed_position_size();
        if (signal_position < 0.0) {
            strategy_close("Short", "reverse");
            strategy_cancel("Bracket-Short");
        }
        strategy_entry("Long", true, kNaN, kNaN, long_qty_);
        strategy_exit("Bracket-Long", "Long", 500.0, 50.0);
    }

    void feed(const std::vector<double>& levels) {
        std::vector<Bar> bars;
        for (const double level : levels)
            bars.push_back({level, level, level, level, 1.0, at(static_cast<int>(bars.size()))});
        run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        CHECK(last_error().empty());
    }

    int calls_before(int bar) const {
        int calls = 0;
        for (int i = 0; i < trade_count(); ++i) {
            const Trade t = get_trade(i);
            if (t.exit_id == "Close position order" && t.exit_time < at(bar)) ++calls;
        }
        return calls;
    }

    // The short's units closed on `bar`.
    double short_closed_on(int bar) const {
        double units = 0.0;
        for (int i = 0; i < trade_count(); ++i) {
            const Trade t = get_trade(i);
            if (!t.is_long && t.exit_time >= at(bar) && t.exit_time < at(bar + 1)) units += t.qty;
        }
        return units;
    }

private:
    double short_qty_, long_qty_;
};

const std::vector<double> kRising = {100.0, 100.0, 100.0, 100.2, 100.2, 100.2,
                                     100.7, 100.7, 100.7, 100.7, 100.7};

void reversal_after_calls() {
    // T5: the long's own quantity costs more than the account holds after
    // the calls; the entry keeps its closing leg and opens the rest long.
    ReverseBook book(kShortQty, kShortQty);
    book.feed(kRising);
    CHECK(book.calls_before(kSignalBar) == 2);
    const double rest = -book.signal_position;
    CHECK(rest > 0.0 && rest < kShortQty);
    // Every unit of the short lost at least 0.2 before any call, so the
    // equity at the reverse bar is below the long's own margin.
    CHECK(kShortQty * kRising.back() * kMarginPercent / 100.0 > kCapital - kShortQty * 0.2);
    CHECK(book.short_closed_on(kSignalBar) == rest);
    CHECK(book.after_position == rest);
}

void affordable_reversal() {
    // T6: no call; the whole short closes and an affordable long opens.
    constexpr double long_qty = 1000.0;
    ReverseBook book(kShortQty, long_qty);
    book.feed(std::vector<double>(kSignalBar + 2, 100.0));
    CHECK(book.calls_before(kSignalBar) == 0);
    CHECK(book.signal_position == -kShortQty);
    CHECK(book.short_closed_on(kSignalBar) == kShortQty);
    CHECK(book.after_position >= long_qty);
}

void unaffordable_from_flat() {
    // T7: from flat, an explicit quantity the equity cannot margin never
    // opens in full; this path keeps its present outcome.
    constexpr double long_qty = 20000.0;
    ReverseBook book(0.0, long_qty);
    book.feed(std::vector<double>(kSignalBar + 2, 100.0));
    CHECK(book.signal_position == 0.0);
    CHECK(book.after_position >= 0.0 && book.after_position < long_qty);
    CHECK(book.after_position * 100.0 * kMarginPercent / 100.0 <= kCapital);
}

}  // namespace

int main() {
    std::printf("=== a reversal behind a close, orders processed on close ===\n");
    std::printf("T5: after two margin calls, an unaffordable long\n");
    reversal_after_calls();
    std::printf("T6: no margin call, an affordable long\n");
    affordable_reversal();
    std::printf("T7: an unaffordable entry from flat\n");
    unaffordable_from_flat();

    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed ? 1 : 0;
}
