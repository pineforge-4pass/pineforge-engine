#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;

struct Order {
    int submit, close;
    const char* id;
};

struct FillPair {
    int entry_minute, exit_minute;
    const char* id;
};

enum class Limit { Losses, Fills, Both };
constexpr int hour = 60, day = 24 * hour;
constexpr char two_legs[] = "1500-0500,0845-1345";

class Orders final : public source::PineStrategyHost {
public:
    Orders(Limit limit, bool buy, const std::vector<Order>& orders, const char* session)
        : buy_(buy), orders_(orders) {
        source::PineStrategyConfig cfg{};
        cfg.initial_capital = 10000;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1;
        cfg.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        cfg.commission_value = 3;
        cfg.slippage = 0;
        cfg.process_orders_on_close = limit != Limit::Losses;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session(session);
        if (limit != Limit::Fills) set_pine_risk_max_cons_loss_days(2);
        if (limit != Limit::Losses) set_pine_risk_max_intraday_filled_orders(6);
    }

private:
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        for (const auto& order : orders_) {
            if (i == order.submit) strategy_entry(order.id, buy_);
            if (i == order.close) strategy_close_all();
        }
    }

    bool buy_;
    const std::vector<Order>& orders_;
};

bool check(const char* name, Limit limit, bool buy, const std::vector<int>& minutes,
           const std::vector<Order>& orders, const std::vector<FillPair>& expected,
           const char* session = two_legs) {
    constexpr std::int64_t monday = 978912000000LL;  // 2001-01-08 00:00 UTC
    std::vector<Bar> bars;
    for (int minute : minutes)
        bars.push_back({100, 100, 100, 100, 10, monday + minute * 60000LL});
    Orders host(limit, buy, orders, session);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!host.last_error().empty()) {
        std::fprintf(stderr, "NOT COMPARED %s: expected a completed run, got %s\n",
                     name, host.last_error().c_str());
        return false;
    }
    const auto count = host.closed_trade_count();
    if (count != expected.size()) {
        std::fprintf(stderr, "FAIL %s: expected %zu closed trades, got %zu; fills NOT COMPARED\n",
                     name, expected.size(), count);
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const Trade& got = host.get_trade(static_cast<int>(i));
        const auto& want = expected[i];
        if (got.entry_id != want.id || got.is_long != buy || got.qty != 1
            || got.entry_time != monday + want.entry_minute * 60000LL
            || got.exit_time != monday + want.exit_minute * 60000LL
            || got.entry_price != 100 || got.exit_price != 100 || got.pnl != -6) {
            std::fprintf(stderr, "FAIL %s trade %zu: expected %s %s 1 @100->100 at minutes %d/%d, net -6; "
                         "got %s %s %g @%g->%g at minutes %lld/%lld, net %g\n",
                         name, i, want.id, buy ? "long" : "short", want.entry_minute, want.exit_minute,
                         got.entry_id.c_str(), got.is_long ? "long" : "short", got.qty,
                         got.entry_price, got.exit_price, (got.entry_time - monday) / 60000LL,
                         (got.exit_time - monday) / 60000LL, got.pnl);
            return false;
        }
    }
    if (host.live_position_size() != 0) {
        std::fprintf(stderr, "FAIL %s: expected flat after the final close, got %g\n",
                     name, host.live_position_size());
        return false;
    }
    std::printf("PASS %s: matched %zu trades by ID, side, units, times, prices and net P&L; flat\n",
                name, count);
    return true;
}

std::vector<int> split_session_minutes() {
    std::vector<int> minutes;
    for (int evening = 0; evening < 4 * day; evening += day) {
        const int morning = evening + day;
        for (int t = evening + 15 * hour; t < morning + 5 * hour; t += 15)
            minutes.push_back(t);
        for (int t = morning + 8 * hour + 45; t < morning + 13 * hour + 45; t += 15)
            minutes.push_back(t);
    }
    return minutes;
}
bool check_market_buy_at_open();
} // namespace

int main() {
    const auto minutes = split_session_minutes();
    const std::vector<Order> losses{{4, 5, "A"}, {100, 101, "B"}, {112, 120, "C"},
                                    {196, 197, "D"}, {292, 293, "E"}};
    const std::vector<FillPair> five{
        {16 * hour + 15, 16 * hour + 30, "A"},
        {day + 21 * hour + 15, day + 21 * hour + 30, "B"},
        {2 * day + 15, 2 * day + 2 * hour + 15, "C"},
        {3 * day + 2 * hour + 15, 3 * day + 2 * hour + 30, "D"},
        {4 * day + 11 * hour, 4 * day + 11 * hour + 15, "E"}
    };

    // Loss streak, long: inferred from 4 tested clocks, not a direct clock read.
    // A loses 6 on the first night; B and C lose 12 together across midnight on
    // the second. Each intervening day leg has bars but no close. The inferred
    // reset admits D and E at the next opens after steps 196 and 292.
    bool ok = check("long loss streak", Limit::Losses, true, minutes, losses, five);
    // Loss streak, short: inferred from 4 tested clocks, not a direct clock read.
    // Selling and buying back at 100 still costs 3 + 3 on each round trip.
    // The inferred reset gives the same five next-open fills and closes.
    ok &= check("short loss streak", Limit::Losses, false, minutes, losses, five);

    // Fill cap across the legs: inferred from 4 tested clocks, not a direct clock read.
    // A and B spend four night fills. C spends two day fills. With the inferred
    // reset D sells at 11:15 (day fill three) and buys back at 02:00 next night.
    ok &= check("four night fills then the third day fill", Limit::Fills, false, minutes,
                {{31, 32, "A"}, {38, 45, "B"}, {57, 59, "C"}, {66, 120, "D"}},
                {{22 * hour + 45, 23 * hour, "A"}, {day + 30, day + 2 * hour + 15, "B"},
                 {day + 9 * hour, day + 9 * hour + 30, "C"},
                 {day + 11 * hour + 15, 2 * day + 2 * hour, "D"}});

    // Single-window control: three round trips spend all six fills; midnight
    // cannot admit X. The next evening renews the budget, so D fills. A/B/C
    // lost 18 in the first session and D lost 6 in the second: the streak
    // blocks Y even with a fresh budget on the third evening.
    ok &= check("single overnight window, both caps", Limit::Both, true,
                {18 * hour, 18 * hour + 15, 19 * hour, 19 * hour + 15, 20 * hour, 20 * hour + 15,
                 day + hour, day + hour + 15, day + 18 * hour, day + 18 * hour + 15,
                 2 * day + 18 * hour, 2 * day + 18 * hour + 15, 2 * day + 18 * hour + 30},
                {{0, 1, "A"}, {2, 3, "B"}, {4, 5, "C"}, {6, 7, "X"},
                 {8, 9, "D"}, {10, 11, "Y"}},
                {{18 * hour, 18 * hour + 15, "A"}, {19 * hour, 19 * hour + 15, "B"},
                 {20 * hour, 20 * hour + 15, "C"}, {day + 18 * hour, day + 18 * hour + 15, "D"}},
                "1800-0300");
    ok &= check_market_buy_at_open();
    return ok ? 0 : 1;
}

namespace {
// Fill cap hit by a market buy at the open; flatten at the opening print.
// Source of the expected close: a TradingView run of this shape (fill cap reached by a market buy
// filled at the open) books the forced close at that open, not at the high. The prices here are synthetic.
// The first entry and its close spend two fills. The third fill buys at the
// next open (booked one ULP above the on-tick open), so the forced sale is at that open, not the high.
bool check_market_buy_at_open() {
    class BuyAtOpen final : public source::PineStrategyHost {
    public:
        BuyAtOpen() {
            source::PineStrategyConfig cfg{};
            cfg.initial_capital = 100000;
            cfg.slippage = 0;
            cfg.process_orders_on_close = false;
            configure_pine_strategy(cfg);
            set_syminfo_timezone("UTC");
            set_syminfo_session("0900-1600");
            set_syminfo_mintick(0.05);
            set_pine_risk_max_intraday_filled_orders(3);
        }
        void on_source_bar(const Bar&) override {
            const int i = pine_bar_index();
            if (i == 0) strategy_entry("first", true);
            if (i == 1) strategy_close("first");
            if (i == 3) strategy_entry("third", true);
        }
    } host;

    constexpr std::int64_t start = 978912000000LL + 9 * 3600000; // 2001-01-08 09:00 UTC
    constexpr std::int64_t step = 900000;
    constexpr double open = 100.05;
    const Bar bars[] = {
        {99.50, 99.50, 99.50, 99.50, 10, start},
        {99.50, 99.50, 99.50, 99.50, 10, start + step},
        {99.50, 99.50, 99.50, 99.50, 10, start + 2 * step},
        {100.00, 100.00, 100.00, 100.00, 10, start + 3 * step},
        {open, 100.30, 99.80, 99.90, 10, start + 4 * step},
        {99.90, 99.90, 99.90, 99.90, 10, start + 5 * step}
    };
    host.run(bars, 6, "15", "15");
    if (!host.last_error().empty() || host.closed_trade_count() != 2) {
        std::fprintf(stderr, "NOT COMPARED G2: expected completed run with 2 trades; got %zu, error='%s'\n",
                     host.closed_trade_count(), host.last_error().c_str());
        return false;
    }
    const Trade first = host.get_trade(0), capped = host.get_trade(1);
    if (first.entry_id != "first" || !first.is_long || first.qty != 1
        || first.entry_time != bars[1].timestamp || first.exit_time != bars[2].timestamp
        || capped.entry_id != "third" || !capped.is_long || capped.qty != 1
        || capped.entry_time != bars[4].timestamp || capped.exit_time != capped.entry_time
        || capped.close_cause != execution::CloseCause::FillCap
        || !(std::abs(capped.entry_price - open) < 1e-9) || host.live_position_size() != 0) {
        std::fprintf(stderr, "NOT COMPARED G2: expected first long 1 on bars 1/2, then third long 1 "
                     "@%.2f and fill-cap exit on bar 4, flat; got %s %s %g on %d/%d, "
                     "%s %s %g @%.2f on %d/%d, exit '%s', position %g\n",
                     open, first.entry_id.c_str(), first.is_long ? "long" : "short", first.qty,
                     first.entry_bar_index, first.exit_bar_index, capped.entry_id.c_str(),
                     capped.is_long ? "long" : "short", capped.qty, capped.entry_price,
                     capped.entry_bar_index, capped.exit_bar_index, capped.exit_comment.c_str(),
                     host.live_position_size());
        return false;
    }
    const bool ok = std::abs(capped.exit_price - open) < 1e-9;
    std::printf("%s G2: third fill at %.2f, expected cap close %.2f, got %.2f\n",
                ok ? "PASS" : "FAIL", capped.entry_price, open, capped.exit_price);
    return ok;
}
} // namespace
