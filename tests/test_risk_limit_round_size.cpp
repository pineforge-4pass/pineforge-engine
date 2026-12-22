// Derived (a risk limit reached by the first of two fills on one tick; rule 2, one account look after the whole round); made-up prints
// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <iostream>
#include <iterator>

namespace {
using namespace pineforge;

constexpr std::int64_t start = 2'051'222'400'000; // 2035-01-01 00:00 UTC
constexpr std::int64_t bar_ms = 15 * 60'000;
constexpr Bar bars[] = {
    {100, 102, 98, 100, 1, start},
    {100, 102, 98, 100, 1, start + bar_ms},
    { 90,  92, 88,  90, 1, start + 2 * bar_ms}, // Both orders trade at this open.
    { 90,  92, 88,  90, 1, start + 3 * bar_ms},
};

struct Book final : source::PineStrategyHost {
    explicit Book(bool by_loss) {
        source::PineStrategyConfig config;
        config.initial_capital = 100'000;
        config.margin_long = config.margin_short = 100;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_timezone("UTC");
        // The one unit held loses at most 2 before the gap, and 10 at it.
        if (by_loss) set_pine_risk_max_intraday_loss(8, false);
        // P1 is fill one, so P2 reaches the cap and S is still to trade.
        else set_pine_risk_max_intraday_filled_orders(2);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_order("P1", true, 1);
        if (i == 1) {
            before = signed_position_size();
            strategy_order("P2", true, 2);
            strategy_order("S", false, 1);
        }
        if (i == 2) {
            after = signed_position_size();
            fills = broker_fill_event_seq_;
        }
    }

    double before = 0, after = -1;
    std::uint64_t fills = 0;
};

struct Expected {
    const char* entry;
    int first, units;
    double buy;
};

bool check(bool by_loss) {
    const char* name = by_loss ? "daily loss" : "fill cap";
    const char* limit = by_loss ? "Close Position (Max intraday Loss)"
                                : "Close Position (Max number of filled orders in one day)";
    Book book(by_loss);
    constexpr int count = std::size(bars);
    book.run(bars, count, "15", "15");
    if (book.last_run_status() || !book.last_error().empty()
        || book.script_bars_processed() != count || book.before != 1) {
        std::cerr << "NOT COMPARED " << name << ": status " << book.last_run_status() << "/0, error '"
                  << book.last_error() << "'/'', bars " << book.script_bars_processed() << '/' << count
                  << ", held before the gap " << book.before << "/1\n";
        return false;
    }
    // 1 + 2 - 1 = 2 units are held after both fills. The limit's one order
    // sells those 2 at the same open: not the 3 held between the fills.
    const Expected trades[] = {
        {"P1", 1, 1, bars[1].open}, // S sells the oldest unit.
        {"P2", 2, 2, bars[2].open}, // The limit's order sells the rest.
    };
    bool ok = true;
    if (book.trade_count() != 2 || book.fills != 4 || book.after != 0 || book.live_position_size() != 0) {
        std::cerr << "FAIL " << name << ": closed trades " << book.trade_count() << "/2, fills "
                  << book.fills << "/4, held after the open " << book.after << "/0, at the end "
                  << book.live_position_size() << "/0\n";
        ok = false;
    }
    for (int i = 0; i < book.trade_count(); ++i) {
        const auto t = book.get_trade(i);
        const auto& exit = t.exit_comment.empty() ? t.exit_id : t.exit_comment;
        const auto& w = trades[i ? 1 : 0];
        const char* closer = i ? limit : "S";
        if (i < 2 && t.entry_id == w.entry && exit == closer && t.is_long && t.qty == w.units
            && t.entry_time == bars[w.first].timestamp && t.exit_time == bars[2].timestamp
            && std::abs(t.entry_price - w.buy) < 1e-8 && std::abs(t.exit_price - bars[2].open) < 1e-8)
            continue;
        std::cerr << "FAIL " << name << " trade " << i + 1 << ": entry " << t.entry_id << '/' << w.entry
                  << ", exit '" << exit << "'/'" << closer << "', long " << t.is_long << "/1, units "
                  << t.qty << '/' << w.units << ", times " << t.entry_time << '/' << bars[w.first].timestamp
                  << ' ' << t.exit_time << '/' << bars[2].timestamp << ", prices " << t.entry_price << '/'
                  << w.buy << ' ' << t.exit_price << '/' << bars[2].open << '\n';
        ok = false;
    }
    return ok;
}
} // namespace

int main() {
    // Run both limits even if the first one fails.
    const bool loss = check(true);
    const bool cap = check(false);
    return loss && cap ? 0 : 1;
}
