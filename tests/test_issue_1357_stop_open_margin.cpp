#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

constexpr double kMissing = std::numeric_limits<double>::quiet_NaN();
constexpr double kSignal = 83.0;
constexpr double kOpen = 81.0;
constexpr double kCover = 83.0;
constexpr double kUnits = 12.0;

class StopOpening final : public source::PineStrategyHost {
public:
    StopOpening() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 3000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.margin_long = config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 4.0;
        config.pyramiding = 1;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(3.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        strategy_entry("Short", false, kMissing, 82.0, kUnits);
        strategy_exit("Cover", "Short", kMissing, kCover);
    }
};
}

int main() {
    // The short costs 2988 at the signal and 2916 at the next open.
    // Its entry fee leaves equity 32.64 short at the open, less than
    // one unit's margin. The protective stop is reached on the later rise.
    const pineforge::Bar bars[] = {
        {kSignal, kSignal, kSignal, kSignal, 1.0, 900'000},
        {kOpen, 85.0, 79.0, 82.0, 1.0, 1'800'000},
        {82.0, 82.0, 82.0, 82.0, 1.0, 2'700'000},
    };
    StopOpening book;
    book.run(bars, 3, "15", "15");
    if (book.last_run_status() != 0 || !book.last_error().empty()) {
        std::fprintf(stderr, "NOT COMPARED: status %d expected 0; error '%s' expected ''\n",
                     book.last_run_status(), book.last_error().c_str());
        return 1;
    }
    if (book.trade_count() != 2) {
        std::fprintf(stderr, "FAIL: closed trades %d expected 2; trade details NOT COMPARED\n",
                     book.trade_count());
        return 1;
    }
    const auto call = book.get_trade(0);
    const auto cover = book.get_trade(1);
    const auto is_opening = [](const pineforge::Trade& row) {
        return !row.is_long && row.entry_id == "Short" && row.entry_bar_index == 1
            && row.entry_price == kOpen && row.exit_bar_index == 1;
    };
    // Not measured on TradingView with an owned script; the stored TradingView reading
    // named in the margin open rules test has no date.
    if (!is_opening(call) || !is_opening(cover)
        || call.exit_comment != "Margin call" || call.exit_price != kOpen || call.qty != 1.0
        || cover.exit_id != "Cover" || cover.exit_price != kCover || cover.qty != kUnits - 1.0
        || book.live_position_size() != 0.0) {
        std::fprintf(stderr, "FAIL: expected a call for one at the open, then the stop for the rest; "
                     "got '%s' %.17g at %.17g and '%s' %.17g at %.17g; position %.17g\n",
                     call.exit_comment.c_str(), call.qty, call.exit_price,
                     cover.exit_id.c_str(), cover.qty, cover.exit_price, book.live_position_size());
        return 1;
    }
    return 0;
}
