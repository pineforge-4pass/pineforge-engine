#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>

#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

namespace {
using namespace pineforge;

constexpr Bar flat_bar(int index, double price) {
    constexpr std::int64_t start = 1'704'067'200'000LL;
    return {price, price, price, price, 1000.0, start + 60'000LL * index};
}

// The signal close and following open agree at each order.
constexpr std::array<Bar, 6> bars{{
    flat_bar(0, 100.0), flat_bar(1, 100.0),
    flat_bar(2, 101.0), flat_bar(3, 101.0),
    flat_bar(4, 98.0), flat_bar(5, 98.0)
}};

class Reversal final : public source::PineStrategyHost {
public:
    Reversal(bool process_on_close, bool close_before_reverse)
        : close_before_reverse_(close_before_reverse) {
        source::PineStrategyConfig config;
        config.initial_capital = 10'000.0;
        config.pyramiding = 1;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 2.0;
        config.margin_long = config.margin_short = 0.0;
        config.process_orders_on_close = process_on_close;
        config.calc_on_order_fills = false;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 0.25);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            strategy_entry("LONG", true);
            break;
        case 2:
            if (close_before_reverse_) strategy_close("LONG");
            strategy_entry("SHORT", false);
            break;
        case 4:
            strategy_close("SHORT");
            break;
        }
    }

private:
    bool close_before_reverse_;
};

void print_trade(const char* timing, const char* form, std::size_t index, const Trade& trade) {
    std::printf("%s/%s trade %zu: entry=%s side=%s entry_bar=%d exit_bar=%d "
                "entry_price=%.17g exit_price=%.17g qty=%.17g\n",
                timing, form, index, trade.entry_id.c_str(), trade.is_long ? "long" : "short",
                trade.entry_bar_index, trade.exit_bar_index,
                trade.entry_price, trade.exit_price, trade.qty);
}

int compare(bool process_on_close) {
    const char* timing = process_on_close ? "on-close" : "next-open";
    Reversal rev_sb(process_on_close, true);
    Reversal rev_eo(process_on_close, false);
    rev_sb.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    rev_eo.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);

    if (rev_sb.last_run_status() != 0 || rev_eo.last_run_status() != 0
        || !rev_sb.last_error().empty() || !rev_eo.last_error().empty()) {
        std::printf("NOT COMPARED %s: rev-sb status=%d error='%s'; rev-eo status=%d error='%s'\n",
                    timing, rev_sb.last_run_status(), rev_sb.last_error().c_str(),
                    rev_eo.last_run_status(), rev_eo.last_error().c_str());
        return 2;
    }
    const auto sb_count = rev_sb.closed_trade_count();
    const auto eo_count = rev_eo.closed_trade_count();
    for (std::size_t i = 0; i < eo_count; ++i)
        print_trade(timing, "rev-eo", i, rev_eo.get_trade(static_cast<int>(i)));
    for (std::size_t i = 0; i < sb_count; ++i)
        print_trade(timing, "rev-sb", i, rev_sb.get_trade(static_cast<int>(i)));
    if (sb_count != 2 || eo_count != 2) {
        std::printf("NOT COMPARED %s: expected two closed trades; rev-sb=%zu; rev-eo=%zu\n",
                    timing, sb_count, eo_count);
        return 2;
    }

    bool same = rev_sb.live_position_size() == 0.0 && rev_eo.live_position_size() == 0.0;
    for (std::size_t i = 0; i < eo_count; ++i) {
        const Trade sb = rev_sb.get_trade(static_cast<int>(i));
        const Trade eo = rev_eo.get_trade(static_cast<int>(i));
        const bool expected_long = i == 0;
        same &= sb.is_long == expected_long && eo.is_long == expected_long
            && sb.entry_id == eo.entry_id
            && sb.entry_bar_index == eo.entry_bar_index && sb.exit_bar_index == eo.exit_bar_index
            && sb.entry_price == eo.entry_price && sb.exit_price == eo.exit_price
            && sb.qty == eo.qty;
    }
    std::printf("%s %s: rev-sb vs rev-eo trade lists; final positions=%g,%g\n",
                same ? "PASS" : "FAIL", timing,
                rev_sb.live_position_size(), rev_eo.live_position_size());
    return same ? 0 : 1;
}

class CloseThenEnter final : public source::PineStrategyHost {
public:
    CloseThenEnter(bool round_trip, double margin) : round_trip_(round_trip) {
        source::PineStrategyConfig config;
        config.initial_capital = 120.0;
        if (!round_trip) config.pyramiding = 1;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100.0;
        config.margin_long = config.margin_short = margin;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
        set_syminfo_metadata("qty_step", 0.25);
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0:
            strategy_entry("SHORT", false);
            break;
        case 2:
            before_close = live_position_size();
            strategy_close("SHORT");
            if (round_trip_) {
                strategy_entry("LONG", true);
                strategy_close("LONG");
                strategy_entry("SHORT", false);
            } else {
                strategy_entry("first", true);
                strategy_entry("second", true);
            }
            break;
        case 3:
            after_entry = live_position_size();
            break;
        case 4:
            strategy_close_all();
            break;
        }
    }

    double before_close = 0.0;
    double after_entry = 0.0;

private:
    bool round_trip_;
};

struct ExpectedTrade {
    const char* id;
    const char* exit_id;
    bool is_long;
    int entry_bar;
    int exit_bar;
};

template <std::size_t N>
int check_closed_trades(bool round_trip, const char* row,
                        const std::array<ExpectedTrade, N>& expected, double margin = 0.0) {
    CloseThenEnter strategy(round_trip, margin);
    strategy.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    if (strategy.last_run_status() != 0 || !strategy.last_error().empty()
        || strategy.before_close != -1.0) {
        std::printf("NOT COMPARED %s: status=%d (expected 0) error='%s' (expected empty); "
                    "position before close=%g (expected -1)\n",
                    row, strategy.last_run_status(), strategy.last_error().c_str(),
                    strategy.before_close);
        return 2;
    }
    const auto count = strategy.closed_trade_count();
    for (std::size_t i = 0; i < count; ++i)
        print_trade("next-open", row, i, strategy.get_trade(static_cast<int>(i)));
    if (count != N) {
        std::printf("NOT COMPARED %s: closed trade count=%zu (expected %zu)\n",
                    row, count, N);
        return 2;
    }
    const double expected_after_entry = expected[N - 1].is_long ? 1.0 : -1.0;
    bool same = strategy.after_entry == expected_after_entry
        && strategy.live_position_size() == 0.0;
    for (std::size_t i = 0; i < N; ++i) {
        const Trade trade = strategy.get_trade(static_cast<int>(i));
        const auto& want = expected[i];
        const bool exit_matches = !want.exit_id || trade.exit_id == want.exit_id;
        if (!exit_matches)
            std::printf("FAIL %s: trade %zu exit id='%s' (expected '%s')\n",
                        row, i, trade.exit_id.c_str(), want.exit_id);
        same &= trade.entry_id == want.id && exit_matches
            && trade.is_long == want.is_long
            && trade.entry_bar_index == want.entry_bar && trade.exit_bar_index == want.exit_bar
            && trade.qty == 1.0;
    }
    std::printf("%s %s: closed trades (ids where specified, side, entry and exit bars, one unit); "
                "position after entry=%g (expected %g); final position=%g (expected 0)\n",
                same ? "PASS" : "FAIL", row, strategy.after_entry, expected_after_entry,
                strategy.live_position_size());
    return same ? 0 : 1;
}
} // namespace

int main() {
    const int next_open = compare(false);
    const int on_close = compare(true);
    // Both buys fill first: one closes the short, one opens the long. The
    // last entry closes that long and opens the new short. The close of LONG
    // has nothing open to close. Recorded on TradingView, 2026-12-13.
    const int round_trip = check_closed_trades(true, "round-trip",
        std::array<ExpectedTrade, 3>{{
            {"SHORT", nullptr, false, 1, 3},
            {"LONG", nullptr, true, 3, 3},
            {"SHORT", nullptr, false, 3, 5},
        }});
    // The same four calls at margin 100: only the first turn happens. The
    // second entry of SHORT does not fill and the long stays to the end.
    // Recorded on TradingView, 2026-12-02 and 2026-12-13; the prices here are
    // our own.
    const int round_trip_margin = check_closed_trades(true, "round-trip margin 100",
        std::array<ExpectedTrade, 2>{{
            {"SHORT", nullptr, false, 1, 3},
            {"LONG", nullptr, true, 3, 5},
        }}, 100.0);
    const int one_lot = check_closed_trades(false, "one-lot-after-close",
        std::array<ExpectedTrade, 2>{{
            {"SHORT", "Close entry(s) order SHORT", false, 1, 3},
            {"first", "Close position order", true, 3, 5},
        }});
    int status = next_open > on_close ? next_open : on_close;
    if (round_trip > status) status = round_trip;
    if (round_trip_margin > status) status = round_trip_margin;
    if (one_lot > status) status = one_lot;
    return status;
}
