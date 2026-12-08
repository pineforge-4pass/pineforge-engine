#include <array>
#include <cstdint>
#include <cstdio>
#include <limits>

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1704067200000LL;
constexpr std::int64_t step = 900000LL;

enum class Row { LongFlip, LongControl, ShortFlipAfterEntries };

class Script final : public source::PineStrategyHost {
public:
    Script(Row row, bool long_side) : row_(row), long_side_(long_side) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 2;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            strategy_entry("held", long_side_, missing, missing, 1.0);
            break;
        case 1:
            strategy_exit("guard", "held", missing, long_side_ ? 95.0 : 105.0);
            break;
        case 2:
            strategy_entry("turn", !long_side_, missing, missing, 1.0);
            strategy_entry("return", long_side_, missing, missing, 1.0);
            if (row_ == Row::ShortFlipAfterEntries)
                strategy_exit("guard", "held", missing, 105.0);
            break;
        case 3:
            position_after = live_position_size();
            break;
        case 4:
            strategy_close_all();
            break;
        }
    }

    double position_after = missing;

private:
    Row row_;
    bool long_side_;
};

bool run(Row row, bool long_side, bool through_stop) {
    std::array<Bar, 6> bars{};
    for (int i = 0; i < static_cast<int>(bars.size()); ++i) {
        // Only a through-stop row moves bar 3 past the guard exit's level (95 long,
        // 105 short): long 90/96/89/90, short 110/111/109/110. The control keeps the
        // flat bar 100/101/99/100 (a valid bar), so that level is never reached.
        const bool moved = i == 3 && through_stop;
        bars[static_cast<std::size_t>(i)] = {
            moved ? (long_side ? 90.0 : 110.0) : 100.0,
            moved ? (long_side ? 96.0 : 111.0) : 101.0,
            moved ? (long_side ? 89.0 : 109.0) : 99.0,
            moved ? (long_side ? 90.0 : 110.0) : 100.0,
            1000.0, start + i * step};
    }
    Script script(row, long_side);
    script.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    const double expected = row == Row::LongControl ? 1.0 : 0.0;
    const bool ok = script.last_error().empty() && script.position_after == expected;
    std::printf("%s %s %s: position=%g trades=%zu\n",
                ok ? "PASS" : "FAIL",
                row == Row::LongFlip ? "long-flip" :
                row == Row::LongControl ? "long-control" : "short-flip-after-entries",
                through_stop ? (long_side ? "long" : "short") : "control",
                script.position_after, script.closed_trade_count());
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    ok &= run(Row::LongFlip, true, true);
    ok &= run(Row::LongControl, true, false);
    ok &= run(Row::ShortFlipAfterEntries, false, true);
    return ok ? 0 : 1;
}
