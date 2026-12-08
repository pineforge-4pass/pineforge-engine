#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

// #1449: strategy.risk.max_cons_loss_days on daily bars. Measured on TradingView with owned
// scripts (2026-12-08): a script whose every trade loses (a cash commission per order, the entry filled at
// one daily open and the close at the next) and max_cons_loss_days(2) lists its first round
// trip and no later trade, on daily charts of four session clocks; with the cap at 1000000 the
// same script lists all its round trips. One round trip makes two losing days: the entry's
// commission is charged when the entry fills, so the entry day loses, and so does the day the
// close fills. Bars and prices here are synthetic.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60000, hour = 60 * minute, day = 24 * hour;
constexpr std::int64_t monday = 978912000000LL;  // 2001-01-08 00:00 UTC; no clock change till April
constexpr int bar_count = 26;

struct Clock {
    const char* session;
    const char* timezone;
    std::int64_t open;  // each daily bar's open, from the UTC midnight of its trading date
};

// The session opens the evening before the bar's trading date: 17:00 CST is 23:00 UTC.
constexpr Clock overnight{"1700-1600", "America/Chicago", 23 * hour - day};
// The bar opens at the session open on its own date: 09:30 EST is 14:30 UTC.
constexpr Clock day_session{"0930-1600", "America/New_York", 14 * hour + 30 * minute};
// A continuous UTC session: the bar opens at UTC midnight.
constexpr Clock all_day{"24x7", "UTC", 0};

// The script bars that send the entry and close_all; each order fills at the next bar's open.
struct RoundTrip {
    int submit, close;
    const char* id;
};

// One-day round trips, and C held over four days.
const std::vector<RoundTrip> trips = {
    {2, 3, "A"}, {7, 8, "B"}, {11, 15, "C"}, {18, 19, "D"}, {22, 23, "E"}};

class DailyTrips final : public source::PineStrategyHost {
public:
    DailyTrips(const Clock& clock, bool buy, int cap) : buy_(buy) {
        source::PineStrategyConfig cfg{};
        cfg.initial_capital = 10000;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1;
        cfg.pyramiding = 4;
        cfg.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        cfg.commission_value = 3;
        cfg.slippage = 0;
        cfg.process_orders_on_close = false;
        configure_pine_strategy(cfg);
        set_syminfo_timezone(clock.timezone);
        set_syminfo_session(clock.session);
        set_pine_risk_max_cons_loss_days(cap);
    }

private:
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        for (const auto& trip : trips) {
            if (i == trip.submit) strategy_entry(trip.id, buy_);
            if (i == trip.close) strategy_close_all();
        }
    }

    bool buy_;
};

// Runs the round trips on flat daily bars (every trade nets -6: two fees of 3) and expects the
// first `expected` of them, each filled at the opens after its two script bars, then flat.
bool check(const char* name, const Clock& clock, bool buy, int cap, std::size_t expected) {
    std::vector<Bar> bars;
    for (int d = 0; d < bar_count; ++d) {  // trading dates Monday to Friday
        const std::int64_t date = monday + d / 5 * 7 * day + d % 5 * day;
        bars.push_back({100, 100, 100, 100, 10, date + clock.open});
    }
    DailyTrips runner(clock, buy, cap);
    runner.run(bars.data(), static_cast<int>(bars.size()), "D", "D");
    if (!runner.last_error().empty()) {
        std::fprintf(stderr, "NOT COMPARED %s: expected a completed run, got %s\n",
                     name, runner.last_error().c_str());
        return false;
    }
    const auto count = runner.closed_trade_count();
    if (count != expected) {
        std::fprintf(stderr, "FAIL %s: expected %zu closed trades, got %zu; fills NOT COMPARED\n",
                     name, expected, count);
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const Trade& got = runner.get_trade(static_cast<int>(i));
        const auto& want = trips[i];
        const std::int64_t entry_time = bars[want.submit + 1].timestamp;
        const std::int64_t exit_time = bars[want.close + 1].timestamp;
        if (got.entry_id != want.id || got.is_long != buy || got.qty != 1
            || got.entry_time != entry_time || got.exit_time != exit_time
            || got.entry_price != 100 || got.exit_price != 100 || got.pnl != -6) {
            std::fprintf(stderr, "FAIL %s trade %zu: expected %s %s 1 @100->100 on bars %d/%d, "
                         "net -6; got %s %s %g @%g->%g, entry %s, exit %s, net %g\n",
                         name, i, want.id, buy ? "long" : "short", want.submit + 1,
                         want.close + 1, got.entry_id.c_str(), got.is_long ? "long" : "short",
                         got.qty, got.entry_price, got.exit_price,
                         got.entry_time == entry_time ? "on time" : "off time",
                         got.exit_time == exit_time ? "on time" : "off time", got.pnl);
            return false;
        }
    }
    if (runner.live_position_size() != 0) {
        std::fprintf(stderr, "FAIL %s: expected flat after the last close, got %g\n",
                     name, runner.live_position_size());
        return false;
    }
    std::printf("PASS %s: %zu of %zu round trips matched by ID, side, units, times, prices and "
                "net P&L; flat\n", name, count, trips.size());
    return true;
}
} // namespace

int main() {
    bool ok = true;
    // A's entry and exit fees make both days lose, so B never fills.
    // The short row sells to open and buys to close with the same fees.
    ok &= check("overnight session long", overnight, true, 2, 1);
    ok &= check("overnight session short", overnight, false, 2, 1);
    ok &= check("24x7 UTC long", all_day, true, 2, 1);
    ok &= check("day session long", day_session, true, 2, 1);
    // Controls: with the cap out of reach every round trip fills.
    ok &= check("overnight session control", overnight, true, 1000000, trips.size());
    ok &= check("day session control", day_session, true, 1000000, trips.size());
    return ok ? 0 : 1;
}
