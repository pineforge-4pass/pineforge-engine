// docs/order-machine.md, "The margin call": "A new lot is looked at by the account first, then its
// exits are made. If that look finds that a limit is reached, they get no order." The prices, the
// sizes and the money here are our own.
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr auto loss = source::kIntradayLossComment;
constexpr auto margin = "Close position order";

// A price is told by how far it lies from 100 against the lots: 5 is 95 for longs, 105 for shorts.
struct Closed {
    const char* entry;
    const char* exit;
    int units;
    double at;
};

// The lot "first" has ten units from 100, "second" five units and an exit of its own, the stop "X".
// One bar goes from 100 to 10 and back to 8.
struct Row {
    const char* name;
    double amount; // the loss that ends the day, 0 for no limit
    bool waits;    // "second" waits at 5; otherwise it trades at the bar's open
    double stop;
    std::vector<Closed> oldest_first, any;
    int left = 0;
};

const Row rows[] = {
    // At 5 the first ten units have lost 50, more than 40. The limit takes both lots at 10.
    {"stop beyond the entry", 40, true, 6,
     {{"first", loss, 10, 10}, {"second", loss, 5, 10}},
     {{"first", loss, 10, 10}, {"second", loss, 5, 10}}},
    {"stop at the entry's own price", 40, true, 5,
     {{"first", loss, 10, 10}, {"second", loss, 5, 10}},
     {{"first", loss, 10, 10}, {"second", loss, 5, 10}}},

    // 50 is less than 51, so the exit gets its order. The limit is reached later on the way.
    {"loss just below the limit", 51, true, 6,
     {{"first", "X", 5, 6}, {"first", loss, 5, 10}, {"second", loss, 5, 10}},
     {{"second", "X", 5, 6}, {"first", loss, 10, 10}}},

    // At half margin 15 units need 712.50 at 95 and 787.50 at 105. The account has 755 - 50 = 705
    // and 830 - 50 = 780. The 7.50 missing are no whole unit's margin, so the call is for one unit.
    // A call alone withholds nothing: the exit trades, then the call at 10.
    {"margin call", 0, true, 6,
     {{"first", "X", 5, 6}, {"first", margin, 1, 10}},
     {{"second", "X", 5, 6}, {"first", margin, 1, 10}}, 9},

    // At the open nothing is lost. The exit has its order when the loss passes 40 on the way.
    {"entry at the open", 40, false, 6,
     {{"first", "X", 5, 6}, {"first", loss, 5, 10}, {"second", loss, 5, 10}},
     {{"second", "X", 5, 6}, {"first", loss, 10, 10}}},
};

struct Strategy final : source::PineStrategyHost {
    Strategy(const Row& plan, int direction, bool any) : row(plan), side(direction) {
        source::PineStrategyConfig config;
        config.initial_capital = row.amount ? 10'000 : side > 0 ? 755 : 830;
        config.commission_value = 0;
        config.pyramiding = 2;
        config.margin_long = config.margin_short = 50;
        config.process_orders_on_close = false;
        config.close_entries_rule_any = any;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
        set_syminfo_pointvalue(1);
        if (row.amount) set_pine_risk_max_intraday_loss(row.amount, false);
    }

    double price(double against) const { return 100 - side * against; }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("first", side > 0, none, none, 10);
        if (pine_bar_index() == 1) {
            strategy_entry("second", side > 0, row.waits ? price(5) : none, none, 5);
            strategy_exit("X", "second", none, price(row.stop));
        }
    }

    const Row& row;
    const int side; // 1 for longs, -1 for shorts
};

bool check(const Row& row, int side, bool any) {
    Strategy s(row, side, any);
    const double far = s.price(10), last = s.price(8);
    const Bar bars[] = {
        {100, 100, 100, 100, 1, 60'000},
        {100, 100, 100, 100, 1, 120'000},
        {100, std::max(100.0, far), std::min(100.0, far), last, 1, 180'000},
        {last, last, last, last, 1, 240'000},
    };
    s.run(bars, 4, "1", "1");
    const auto label = [&]() -> std::ostream& {
        return std::cerr << row.name << (side > 0 ? ", long" : ", short") << (any ? ", any" : ", oldest first");
    };
    const auto& wanted = any ? row.any : row.oldest_first;
    if (s.last_run_status() || !s.last_error().empty() || s.closed_trade_count() != wanted.size()
        || s.live_position_size() != side * row.left) {
        label() << " NOT COMPARED: expected status 0, no error, " << wanted.size() << " trades and "
                << side * row.left << " units left, got " << s.last_run_status() << " '" << s.last_error()
                << "', " << s.closed_trade_count() << " and " << s.live_position_size() << '\n';
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < wanted.size(); ++i) {
        const auto& want = wanted[i];
        const auto got = s.closed_trade(i);
        const double entered = s.price(row.waits && got.entry_id == "second" ? 5 : 0);
        if (got.is_long == (side > 0) && got.entry_id == want.entry && got.exit_id == want.exit
            && got.qty == want.units && got.entry_price == entered && got.exit_price == s.price(want.at)
            && got.exit_bar_index == 2) continue;
        label() << " FAIL trade " << i << ": expected " << want.units << ' ' << want.entry << " by "
                << want.exit << " on bar 2@" << s.price(want.at) << ", got " << got.qty << ' '
                << got.entry_id << '@' << got.entry_price << " by " << got.exit_id << " on bar "
                << got.exit_bar_index << '@' << got.exit_price << '\n';
        ok = false;
    }
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (int side : {1, -1})
            for (bool any : {false, true}) ok &= check(row, side, any);
    return ok ? 0 : 1;
}
