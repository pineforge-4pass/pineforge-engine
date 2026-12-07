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
    Orders script(limit, buy, orders, session);
    script.run(bars.data(), static_cast<int>(bars.size()), "15", "15");
    if (!script.last_error().empty()) {
        std::fprintf(stderr, "NOT COMPARED %s: expected a completed run, got %s\n",
                     name, script.last_error().c_str());
        return false;
    }
    const auto count = script.closed_trade_count();
    if (count != expected.size()) {
        std::fprintf(stderr, "FAIL %s: expected %zu closed trades, got %zu; fills NOT COMPARED\n",
                     name, expected.size(), count);
        return false;
    }
    for (std::size_t i = 0; i < count; ++i) {
        const Trade& got = script.get_trade(static_cast<int>(i));
        const auto& want = expected[i];
        if (got.entry_id != want.id || got.is_long != buy || got.qty != 1
            || got.entry_time != monday + want.entry_minute * 60000LL
            || got.exit_time != monday + want.exit_minute * 60000LL
            || got.entry_price != 100 || got.exit_price != 100 || got.pnl != -6) {
            std::fprintf(stderr,
                         "FAIL %s trade %zu: expected %s %s 1 @100->100 at minutes %d/%d, net -6; "
                         "got %s %s %g @%g->%g at minutes %lld/%lld, net %g\n",
                         name, i, want.id, buy ? "long" : "short",
                         want.entry_minute, want.exit_minute,
                         got.entry_id.c_str(), got.is_long ? "long" : "short", got.qty,
                         got.entry_price, got.exit_price, (got.entry_time - monday) / 60000LL,
                         (got.exit_time - monday) / 60000LL, got.pnl);
            return false;
        }
    }
    if (script.live_position_size() != 0) {
        std::fprintf(stderr, "FAIL %s: expected flat after the final close, got %g\n",
                     name, script.live_position_size());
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

    // TradingView counts each losing leg in tests/fixtures/cons_loss_days_session_leg_tv/.
    // A loses 6 the first night; B and C lose 12 the next night, across midnight.
    // The intervening day legs have no close and break the streak, so D and E can enter.
    bool ok = check("long loss streak", Limit::Losses, true, minutes, losses, five);
    // The same per-leg loss count from tests/fixtures/cons_loss_days_session_leg_tv/ applies
    // to shorts. Selling and buying back at 100 still costs 3 + 3 on each round trip.
    ok &= check("short loss streak", Limit::Losses, false, minutes, losses, five);

    // TradingView's measured fill count starts over at each leg's open. A and B spend four
    // night fills. C spends two day fills, so D sells at 11:15 and buys back at 02:00 next night.
    ok &= check("four night fills then the third day fill", Limit::Fills, false, minutes,
                {{31, 32, "A"}, {38, 45, "B"}, {57, 59, "C"}, {66, 120, "D"}},
                {{22 * hour + 45, 23 * hour, "A"}, {day + 30, day + 2 * hour + 15, "B"},
                 {day + 9 * hour, day + 9 * hour + 30, "C"},
                 {day + 11 * hour + 15, 2 * day + 2 * hour, "D"}});

    return ok ? 0 : 1;
}
