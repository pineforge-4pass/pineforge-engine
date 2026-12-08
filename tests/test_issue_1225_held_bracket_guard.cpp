#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1704067200000LL;
constexpr std::int64_t step = 900000LL;

// Issue #1225, as measured on TradingView with owned scripts: an exit bracket for a held entry,
// re-placed on each bar, is still working at the open where the script flips with two market
// entries, and its stop is through that open. The call order decides:
// - re-placed AFTER the entry calls, it fills at that open after the flip entries and is booked
//   as an entry of the opposite side under the exit's id; the flip ends flat;
// - re-placed BEFORE the entry calls, it ends with the held position, which the flip leaves
//   on the return's side;
// - with the stop not reached, nothing fills (the control).
enum class Row { LongAfterEntries, LongBeforeEntries, LongControl, ShortAfterEntries };

class Script final : public source::PineStrategyHost {
public:
    explicit Script(Row row) : row_(row), long_side_(row != Row::ShortAfterEntries) {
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
            place_guard();
            break;
        case 2:
            if (row_ == Row::LongBeforeEntries)
                place_guard();
            strategy_entry("turn", !long_side_, missing, missing, 1.0);
            strategy_entry("return", long_side_, missing, missing, 1.0);
            if (row_ != Row::LongBeforeEntries)
                place_guard();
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
    void place_guard() {
        strategy_exit("guard", "held", missing, long_side_ ? 95.0 : 105.0);
    }

    Row row_;
    bool long_side_;
};

const char* row_name(Row row) {
    switch (row) {
    case Row::LongAfterEntries: return "long, guard after the entries";
    case Row::LongBeforeEntries: return "long, guard before the entries";
    case Row::LongControl: return "long control, stop not reached";
    case Row::ShortAfterEntries: return "short, guard after the entries";
    }
    return "?";
}

bool run(Row row) {
    const bool long_side = row != Row::ShortAfterEntries;
    const bool through_stop = row != Row::LongControl;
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
    Script script(row);
    script.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    const bool fills = row == Row::LongAfterEntries || row == Row::ShortAfterEntries;
    const double flip_open = long_side ? 90.0 : 110.0;
    const double want_position = fills ? 0.0 : 1.0;
    std::printf("%s: error='%s' position_after=%g (want %g) closed=%zu\n", row_name(row),
                script.last_error().c_str(), script.position_after, want_position,
                script.closed_trade_count());
    std::size_t guard_rows = 0;
    bool guard_row_ok = false;
    for (std::size_t k = 0; k < script.closed_trade_count(); ++k) {
        const Trade trade = script.get_trade(static_cast<int>(k));
        std::printf("  trade %zu: entry=%s exit=%s qty=%g entry_bar=%d exit_bar=%d"
                    " entry_price=%g exit_price=%g\n",
                    k, trade.entry_id.c_str(), trade.exit_id.c_str(), trade.qty,
                    trade.entry_bar_index, trade.exit_bar_index, trade.entry_price,
                    trade.exit_price);
        if (trade.entry_id == "guard" || trade.exit_id == "guard") {
            ++guard_rows;
            // The filled guard is an entry under its own id at the flip bar's open, and the
            // flip closes it on that bar.
            guard_row_ok = trade.entry_id == "guard" && trade.qty == 1.0
                && trade.entry_bar_index == 3 && trade.entry_price == flip_open
                && trade.exit_bar_index == 3;
        }
    }
    const bool rows_ok = fills ? guard_rows == 1 && guard_row_ok : guard_rows == 0;
    const bool ok = script.last_error().empty() && script.position_after == want_position
        && rows_ok;
    std::printf("%s %s\n", ok ? "PASS" : "FAIL", row_name(row));
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    ok &= run(Row::LongAfterEntries);
    ok &= run(Row::LongBeforeEntries);
    ok &= run(Row::LongControl);
    ok &= run(Row::ShortAfterEntries);
    return ok ? 0 : 1;
}
