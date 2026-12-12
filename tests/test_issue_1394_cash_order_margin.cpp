#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

constexpr double kMissing = std::numeric_limits<double>::quiet_NaN();
constexpr double kOpen = 73.0;
constexpr double kNextOpen = 68.0;
constexpr double kUnits = 12.0;
constexpr double kFee = 43.0;

class CashFeeOpening final : public source::PineStrategyHost {
public:
    CashFeeOpening() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = kUnits * kOpen + 2.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = kFee;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("Long", true, kMissing, kMissing, kUnits);
        if (pine_bar_index() == 1) strategy_close("Long", "close the remainder");
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.request().label == "Long") {
            ++openings;
            opened = event.opened_units;
            price = event.resolved_price;
            bar = event.interval_index();
        }
    }

    int openings = 0;
    double opened = 0.0;
    double price = kMissing;
    int bar = -1;
};

int check_cash_calls(double high) {
    // The opening fee leaves a deficit of 41. The first sale releases
    // 73 of margin but pays another 43, so the survivor is still short
    // by 11. A second sale of one unit at a later print covers that
    // deficit and its own ticket, even at the low.
    const pineforge::Bar bars[] = {
        {kOpen, kOpen, kOpen, kOpen, 1.0, 900'000},
        {kOpen, high, 64.0, kNextOpen, 1.0, 1'800'000},
        {kNextOpen, kNextOpen, kNextOpen, kNextOpen, 1.0, 2'700'000},
    };
    CashFeeOpening book;
    book.run(bars, 3, "15", "15");
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.openings != 1 || book.opened != kUnits || book.price != kOpen || book.bar != 1) {
        std::fprintf(stderr, "NOT COMPARED: expected status 0, no error, one long of %.17g at %.17g on bar 1; "
                     "got status %d, error '%s', %d openings, %.17g at %.17g on bar %d\n",
                     kUnits, kOpen, book.last_run_status(), book.last_error().c_str(),
                     book.openings, book.opened, book.price, book.bar);
        return 1;
    }
    if (book.trade_count() != 3) {
        std::fprintf(stderr, "FAIL: closed trades %d expected 3; trade details NOT COMPARED\n",
                     book.trade_count());
        return 1;
    }
    const auto first = book.get_trade(0);
    const auto second = book.get_trade(1);
    const auto rest = book.get_trade(2);
    const auto is_opening = [](const pineforge::Trade& row) {
        return row.is_long && row.entry_id == "Long" && row.entry_bar_index == 1
            && row.entry_price == kOpen;
    };
    if (!is_opening(first) || !is_opening(second) || !is_opening(rest)
        || first.exit_comment != "Margin call" || first.exit_price != kOpen
        || first.exit_bar_index != 1 || first.qty != 1.0
        || second.exit_comment != "Margin call" || second.exit_bar_index != 1 || second.qty != 1.0
        || rest.exit_comment != "close the remainder" || rest.exit_bar_index != 2
        || rest.exit_price != kNextOpen || rest.qty != kUnits - 2.0
        || book.live_position_size() != 0.0) {
        std::fprintf(stderr, "FAIL: expected two one-unit calls on the fill bar and a close of %.17g on the next bar; "
                     "got '%s' %.17g at %.17g on bar %d, '%s' %.17g on bar %d, "
                     "'%s' %.17g at %.17g on bar %d; position %.17g\n", kUnits - 2.0,
                     first.exit_comment.c_str(), first.qty, first.exit_price, first.exit_bar_index,
                     second.exit_comment.c_str(), second.qty, second.exit_bar_index,
                     rest.exit_comment.c_str(), rest.qty, rest.exit_price, rest.exit_bar_index,
                     book.live_position_size());
        return 1;
    }
    if (high != kOpen && second.exit_price != high) {
        std::fprintf(stderr, "FAIL: second one-unit call at %.17g expected the high %.17g\n",
                     second.exit_price, high);
        return 1;
    }
    return 0;
}
}

int main() {
    // Not measured on TradingView: on these invented bars each sale releases more margin
    // than its own fee, so the second sale can cover the remaining deficit.
    const int original = check_cash_calls(kOpen);
    // TradingView, 2026-12-11: a second one-unit call in one cash fill.
    // The first sale's fee leaves a shortfall until the distinct high.
    const int distinct_high = check_cash_calls(kOpen + 1.0);
    return original || distinct_high;
}
