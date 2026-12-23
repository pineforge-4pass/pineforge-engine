#include <array>
#include <cmath>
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
constexpr std::int64_t minute = 60000LL;

// Issue #1263, case 1:
// The whole-entry case was not measured on TradingView in this shape. An earlier
// reading (2026-12-04) closed half the held lot before the turn and closed all
// on a later bar, not the next one.
//
// An entry is held, and on bar 1 an opposite limit entry (the turn) is placed
// once, under FIFO, with orders processed on close and recalculated on fills.
// On the bar T where the turn fills, it closes the held entry at its fill price
// and opens its own lot there; close_all closes that lot on T + 1.
// The bar magnifier changes none of this.
// As measured on TradingView on 2026-12-08, after a half close on bar 2 the
// two-unit turn closes the remaining 0.5 unit and opens 1.5 units.
class Script final : public source::PineStrategyHost {
public:
    Script(int target_bar, bool long_side, bool partial_close)
        : target_bar_(target_bar), long_side_(long_side), partial_close_(partial_close) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 2;
        config.process_orders_on_close = true;
        config.calc_on_order_fills = true;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1.0);
        set_syminfo_pointvalue(1.0);
        if (partial_close_) set_syminfo_metadata("qty_step", 0.5);
    }

    void on_source_bar(const Bar&) override {
        // Each call is guarded on the position, as in the measured script, so a run after a
        // fill on the same bar places nothing twice.
        const double held = std::fabs(live_position_size());
        const int bar = pine_bar_index();
        if (bar == 0 && held == 0.0)
            strategy_entry("held", long_side_, missing, missing, 1.0);
        if (bar == 1 && held != 0.0)
            strategy_entry("turn", !long_side_, long_side_ ? 110.0 : 90.0, missing, 1.0);
        if (partial_close_ && bar == 2 && held == 1.0)
            strategy_close("held", "", 0.5);
        if (bar == target_bar_ + 1 && held != 0.0)
            strategy_close_all();
    }

private:
    int target_bar_;
    bool long_side_;
    bool partial_close_;
};

struct Row {
    const char* entry;
    const char* exit; // nullptr: the exit id is not checked
    double qty;
    int entry_bar;
    int exit_bar;
    double entry_price; // NaN: not checked
    double exit_price;  // NaN: not checked
};

bool same(double actual, double expected) {
    return std::isnan(expected) || std::fabs(actual - expected) <= 1e-9;
}

bool run_case(int target_bar, bool long_side, bool magnifier, bool partial_close) {
    Script script(target_bar, long_side, partial_close);
    // Bar T alone reaches the turn's limit: 110 for a held long, 90 for a held short.
    const auto price = [&](int chart_bar, int field) {
        const bool reach = chart_bar == target_bar;
        const double high = long_side && reach ? 110.0 : 105.0;
        const double low = !long_side && reach ? 90.0 : 95.0;
        return field == 1 ? high : field == 2 ? low : 100.0;
    };
    if (!magnifier) {
        std::array<Bar, 7> bars{};
        for (int i = 0; i < static_cast<int>(bars.size()); ++i) {
            bars[static_cast<std::size_t>(i)] = {
                price(i, 0), price(i, 1), price(i, 2), price(i, 3), 1000.0, start + i * step};
        }
        script.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    } else {
        // Two one-minute bars per two-minute chart bar, both carrying the chart bar's prices.
        std::array<Bar, 14> lower{};
        for (int i = 0; i < static_cast<int>(lower.size()); ++i) {
            const int chart_bar = i / 2;
            lower[static_cast<std::size_t>(i)] = {
                price(chart_bar, 0), price(chart_bar, 1), price(chart_bar, 2),
                price(chart_bar, 3), 500.0, start + i * minute};
        }
        script.run(lower.data(), static_cast<int>(lower.size()), "1", "2", true,
                   4, MagnifierDistribution::ENDPOINTS);
    }

    const double limit = long_side ? 110.0 : 90.0;
    const int t = target_bar;
    const std::array<Row, 2> whole{{
        {"held", "turn", 1.0, 0, t, missing, limit},
        {"turn", nullptr, 1.0, t, t + 1, limit, missing},
    }};
    // TradingView, 2026-12-08: the turn keeps the two units it was sized for on bar 1.
    const std::array<Row, 3> partial{{
        {"held", "Close entry(s) order held", 0.5, 0, 2, missing, missing},
        {"held", "turn", 0.5, 0, t, missing, limit},
        {"turn", "Close position order", 1.5, t, t + 1, limit, missing},
    }};
    const Row* want = partial_close ? partial.data() : whole.data();
    const std::size_t count = partial_close ? partial.size() : whole.size();

    std::printf("%s held, turn on bar %d, %s%s: error='%s' position=%g closed=%zu (want %zu)\n",
                long_side ? "long" : "short", t,
                magnifier ? "magnifier" : "plain", partial_close ? ", half closed on bar 2" : "",
                script.last_error().c_str(),
                script.live_position_size(), script.closed_trade_count(), count);
    for (std::size_t k = 0; k < script.closed_trade_count(); ++k) {
        const Trade row = script.get_trade(static_cast<int>(k));
        std::printf("  trade %zu: entry=%s exit=%s qty=%g entry_bar=%d exit_bar=%d"
                    " entry_price=%g exit_price=%g\n",
                    k, row.entry_id.c_str(), row.exit_id.c_str(), row.qty, row.entry_bar_index,
                    row.exit_bar_index, row.entry_price, row.exit_price);
    }

    bool ok = script.last_error().empty() && script.live_position_size() == 0.0
        && script.closed_trade_count() == count;
    for (std::size_t k = 0; ok && k < count; ++k) {
        const Trade row = script.get_trade(static_cast<int>(k));
        const Row& w = want[k];
        ok = row.entry_id == w.entry && (w.exit == nullptr || row.exit_id == w.exit)
            && row.qty == w.qty && row.entry_bar_index == w.entry_bar
            && row.exit_bar_index == w.exit_bar && same(row.entry_price, w.entry_price)
            && same(row.exit_price, w.exit_price);
    }
    std::printf("%s\n", ok ? "PASS" : "FAIL");
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (const bool long_side : {true, false}) {
        for (const int target_bar : {3, 4}) {
            for (const bool magnifier : {false, true}) {
                for (const bool partial_close : {false, true})
                    ok &= run_case(target_bar, long_side, magnifier, partial_close);
            }
        }
    }
    std::printf("test_issue_1263_late_fifo_guard: %s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
