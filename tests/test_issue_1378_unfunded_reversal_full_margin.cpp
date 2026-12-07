/*
 * test_issue_1378_unfunded_reversal_full_margin.cpp -- at full margin
 * (margin_long = margin_short = 100), pyramiding 0 and explicit quantities,
 * an opposite strategy.entry whose new position the equity cannot fund
 * fills only its closing part at the next open: the long closes there under
 * the reversal's id and no short ever opens. A fundable one reverses.
 *
 * T10: the unfundable reversal keeps only its closing leg.
 * T11: the fundable reversal reverses (control).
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

constexpr double kCapital = 100000.0, kPrice = 100.0;
// Half of what the equity funds at full margin.
constexpr double kLongQty = 500.0;
constexpr int kEntryBar = 0, kReverseBar = 3, kCloseAllBar = 6, kBars = 9;

class FullMarginBook final : public source::PineStrategyHost {
public:
    explicit FullMarginBook(double reverse_qty) : reverse_qty_(reverse_qty) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kCapital;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    std::vector<double> positions;

    void on_source_bar(const Bar& bar) override {
        positions.push_back(signed_position_size());
        if (bar.timestamp == at(kEntryBar)) strategy_entry("L", true, kNaN, kNaN, kLongQty);
        if (bar.timestamp == at(kReverseBar) && signed_position_size() > 0.0)
            strategy_entry("S", false, kNaN, kNaN, reverse_qty_);
        if (bar.timestamp == at(kCloseAllBar)) strategy_close_all();
    }

    void feed() {
        std::vector<Bar> bars;
        for (int i = 0; i < kBars; ++i) bars.push_back({kPrice, kPrice, kPrice, kPrice, 1.0, at(i)});
        run(bars.data(), static_cast<int>(bars.size()), "15", "15");
        CHECK(last_error().empty());
    }

    // The long, closed at the open after the reversal's call by its id.
    void expect_long_closed_by_reversal() const {
        CHECK(trade_count() > 0);
        if (trade_count() == 0) return;
        const Trade t = get_trade(0);
        CHECK(t.is_long && t.entry_id == "L" && t.qty == kLongQty);
        CHECK(t.entry_time == at(kEntryBar + 1));
        CHECK(t.exit_time == at(kReverseBar + 1) && t.exit_id == "S");
    }

private:
    double reverse_qty_;
};

void unfunded_reversal() {
    // T10: one and a half times what the equity funds; the long closes at
    // the next open and nothing opens then or later.
    FullMarginBook book(3.0 * kLongQty);
    book.feed();
    CHECK(book.trade_count() == 1);
    book.expect_long_closed_by_reversal();
    CHECK(book.positions.size() == static_cast<std::size_t>(kBars));
    for (int i = kReverseBar + 1; i < kBars && i < static_cast<int>(book.positions.size()); ++i)
        CHECK(book.positions[i] == 0.0);
}

void funded_reversal() {
    // T11: half of what the equity funds; the long reverses into a short.
    FullMarginBook book(kLongQty);
    book.feed();
    CHECK(book.trade_count() == 2);
    book.expect_long_closed_by_reversal();
    if (book.trade_count() < 2) return;
    const Trade t = book.get_trade(1);
    CHECK(!t.is_long && t.entry_id == "S" && t.qty == kLongQty);
    CHECK(t.entry_time == at(kReverseBar + 1));
    CHECK(book.positions.size() == static_cast<std::size_t>(kBars));
    if (book.positions.size() > static_cast<std::size_t>(kReverseBar + 1))
        CHECK(book.positions[kReverseBar + 1] == -kLongQty);
}

}  // namespace

int main() {
    std::printf("=== a reversal at full margin ===\n");
    std::printf("T10: an unfundable reversal keeps only its closing leg\n");
    unfunded_reversal();
    std::printf("T11: a fundable reversal reverses\n");
    funded_reversal();

    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed ? 1 : 0;
}
