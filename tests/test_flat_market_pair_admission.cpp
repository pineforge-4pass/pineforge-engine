// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Config = source::PineStrategyConfig;
using Host = source::PineStrategyHost;
using Calls = void (*)(Host&);
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();

// Derived: rule 3d sends markets to the next open; rule 13 fills at
// that point, here 50 before slippage. Rule 3c overrides this for K7.
struct Fill {
    std::string id;
    double units;
    double price = 50;
    int bar = 1;
    NativePathPhase phase = NativePathPhase::Open;
    std::string comment = {};
};

// Rule 15: the only closed lot in either two-sided result is long Buy,
// closed by Sell. Only K3 specifies a profit.
struct Closed {
    double units, entry, exit;
    std::optional<double> profit = {};
};

class Pair final : public Host {
public:
    Pair(const Config& config, Calls send) : send_(send) {
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "paper:pair");
        set_syminfo_string("currency", "USD");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 0.001);
        set_margin_call_enabled(true);
    }

    void on_source_bar(const Bar&) override {
        last = pine_bar_index();
        if (last == 0) send_(*this);
        if (last == 1) {
            position = live_position_size();
            trades.clear();
            for (std::size_t i = 0; i < closed_trade_count(); ++i)
                trades.push_back(closed_trade(i));
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        // Each settled position change includes both parts of a reversal.
        const double now = live_position_size();
        fills.push_back({event.request().label, now - previous_, event.resolved_price,
                         event.interval_index(), event.cursor.point.path_phase, event.request().comment});
        previous_ = now;
    }

    int last = -1;
    std::optional<double> position;
    std::vector<Trade> trades;
    std::vector<Fill> fills;

private:
    Calls send_;
    double previous_ = 0;
};

bool matches(double actual, double expected) {
    // Allow binary representation error, well below one tick or quantity step.
    return std::abs(actual - expected) < 1e-10;
}

bool check(const char* row, const Config& config, Calls send, const std::vector<Fill>& fills,
           double position, std::optional<Closed> closed = {}, bool magnify = false) {
    Pair host(config, send);
    // Three flat 15-minute bars, with the same smaller bars available for K9.
    Bar minutes[45];
    for (int i = 0; i < 45; ++i)
        minutes[i] = {50, 50, 50, 50, 1, 86'400'000 + i * 60'000};
    host.run(minutes, 45, "1", "15", magnify);
    if (host.last_run_status() || !host.last_error().empty() || host.last != 2 || !host.position) {
        std::cerr << row << " NOT COMPARED: status " << host.last_run_status() << "/0, error '"
                  << host.last_error() << "'/'', last bar " << host.last << "/2, bar 1 seen "
                  << host.position.has_value() << "/1\n";
        return false;
    }
    const std::size_t count = closed.has_value();
    if (host.fills.size() != fills.size() || host.trades.size() != count) {
        std::cerr << row << " FAIL: fills " << host.fills.size() << '/' << fills.size()
                  << ", closed trades " << host.trades.size() << '/' << count
                  << "; details NOT COMPARED\n";
        return false;
    }
    if (!matches(*host.position, position)) {
        std::cerr << row << " FAIL: bar 1 position " << *host.position << '/' << position << '\n';
        return false;
    }
    for (std::size_t i = 0; i < fills.size(); ++i) {
        const auto& got = host.fills[i];
        const auto& want = fills[i];
        if (got.id != want.id || !matches(got.units, want.units) || !matches(got.price, want.price)
            || got.bar != want.bar || got.phase != want.phase || got.comment != want.comment) {
            std::cerr << row << " FAIL: fill " << i << ' ' << got.id << '/' << want.id
                      << " signed size " << got.units << '/' << want.units << " price "
                      << got.price << '/' << want.price << " bar " << got.bar << '/' << want.bar
                      << " phase " << int(got.phase) << '/' << int(want.phase)
                      << " comment '" << got.comment << "'/'" << want.comment << "'\n";
            return false;
        }
    }
    if (closed) {
        const auto& trade = host.trades.front();
        if (!trade.is_long || trade.entry_id != "Buy" || trade.exit_id != "Sell"
            || !matches(trade.qty, closed->units) || !matches(trade.entry_price, closed->entry)
            || !matches(trade.exit_price, closed->exit)
            || (closed->profit && !matches(trade.pnl, *closed->profit))) {
            std::cerr << row << " FAIL: closed long " << trade.is_long << "/1 "
                      << trade.entry_id << "/Buy " << trade.exit_id << "/Sell size "
                      << trade.qty << '/' << closed->units << " prices " << trade.entry_price
                      << '/' << closed->entry << " and " << trade.exit_price << '/' << closed->exit;
            if (closed->profit) std::cerr << " profit " << trade.pnl << '/' << *closed->profit;
            std::cerr << '\n';
            return false;
        }
    }
    return true;
}

void pair(Host& host) {
    host.strategy_entry("Buy", true);
    host.strategy_entry("Sell", false);
}
} // namespace

int main() {
    Config base;
    base.initial_capital = 2000;
    base.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    base.default_qty_value = 90;
    base.pyramiding = 1;
    base.margin_long = base.margin_short = 100;

    // Rule 18: 2000 * 90% / 50 = 36. By 6 and 4 the second entry
    // needs 72, but 19b tests 72 * 50 against 2000 while still flat.
    // By 15 and 16 a buy alone opens its full size and closes no trade.
    const std::vector<Fill> buy{{"Buy", 36}};
    bool ok = check("A", base, pair, buy, 36);

    // Rule 4 and 5a: B1 uses the only slot, so B2 gets nothing.
    ok &= check("C", base, [](Host& h) {
        h.strategy_entry("B1", true);
        h.strategy_entry("B2", true);
    }, {{"B1", 36}}, 36);

    // Rule 19b rejects S2; by 6 and 4 B1 still occupies B3's slot.
    ok &= check("D", base, [](Host& h) {
        h.strategy_entry("B1", true);
        h.strategy_entry("S2", false);
        h.strategy_entry("B3", true);
    }, {{"B1", 36}}, 36);

    // Rule 19b rejects both sells; 5a has no older Sell to keep.
    ok &= check("E", base, [](Host& h) {
        pair(h);
        h.strategy_entry("Sell", false);
    }, buy, 36);

    // Rule 14: market orders have no group. Rule 19b still rejects Sell.
    ok &= check("F", base, [](Host& h) {
        constexpr int cancel = 1;
        h.strategy_entry("Buy", true, omitted, omitted, omitted, "", "Grp", cancel);
        h.strategy_entry("Sell", false, omitted, omitted, omitted, "", "Grp", cancel);
    }, buy, 36);

    // Rule 4: the same cap applies to the limit after 19b refuses Sell.
    ok &= check("G", base, [](Host& h) {
        pair(h);
        h.strategy_entry("Lim3", true, 45, omitted, 1);
    }, buy, 36);

    // Rule 4 exempts Plain3 from the cap. It passes 19b, 19c and 20;
    // 13 fills both buys in order, and 38 * 50 fits under 21a.
    ok &= check("H", base, [](Host& h) {
        pair(h);
        h.strategy_order("Plain3", true, 2);
    }, {{"Buy", 36}, {"Plain3", 2}}, 38);

    // Rule 4 leaves no Late3 for 8 to cancel after 19b refuses Sell.
    ok &= check("I", base, [](Host& h) {
        pair(h);
        h.strategy_entry("Late3", true);
        h.strategy_cancel("Late3");
    }, buy, 36);

    // Rule 4 sizes the sell at 42 with either fixed or explicit units.
    // Rule 19b rejects 42 * 50 = 2100 in both cases, even with three slots.
    auto fixed = base;
    fixed.default_qty_type = static_cast<int>(QtyType::FIXED);
    fixed.default_qty_value = 21;
    ok &= check("K1", fixed, pair, {{"Buy", 21}}, 21);
    auto three = base;
    three.pyramiding = 3;
    ok &= check("K2", three, [](Host& h) {
        h.strategy_entry("Buy", true, omitted, omitted, 21);
        h.strategy_entry("Sell", false, omitted, omitted, 21);
    }, {{"Buy", 21}}, 21);

    // Rule 19b: 72 * 50 * 40% = 1440. Both pass 19c and 20. By 13,
    // 15 and 16 the buy fills first, then 36 close at zero profit (17)
    // and the remaining 36 open short.
    auto margin = base;
    margin.margin_long = margin.margin_short = 40;
    ok &= check("K3", margin, pair, {{"Buy", 36}, {"Sell", -72}}, -36, Closed{36, 50, 50, 0});

    // Rule 18b and 18c: cut 1800 / (50 * 1.002) to 0.001. Rule 19b
    // refuses the resulting 71.856 sell.
    auto fee = base;
    fee.commission_type = static_cast<int>(CommissionType::PERCENT);
    fee.commission_value = 0.2;
    ok &= check("K4", fee, pair, {{"Buy", 35.928}}, 35.928);

    // Rule 18: 1999.8 at 50.02 buys 39.980; at 49.98 it sells 40.012.
    // Rule 19a removes the latter (40.012 * 50 > 2000). The remaining
    // 39.980 pass 19b, 19c and 20, closing the buy in full (13, 15).
    auto slipped = base;
    slipped.default_qty_value = 99.99;
    slipped.slippage = 2;
    ok &= check("K5", slipped, pair, {{"Buy", 39.980, 50.02}, {"Sell", -39.980, 49.98}},
                0, Closed{39.980, 50.02, 49.98});

    // Rule 3c moves the buy to bar 0's close. Rule 19b already refused Sell.
    auto close = base;
    close.process_orders_on_close = true;
    ok &= check("K7", close, pair, {{"Buy", 36, 50, 0, NativePathPhase::Close}}, 36);

    // Rule 3: the reply on bar 1 sends nothing after 19b refused Sell.
    auto reply = base;
    reply.calc_on_order_fills = true;
    ok &= check("K8", reply, pair, buy, 36);

    // Rule 1: the first smaller open fills only the buy admitted by 19b.
    ok &= check("K9", base, pair, buy, 36, {}, true);

    // Recorded: The larger second buy left no buy to fill. The position stayed flat.
    ok &= check("L1", base, [](Host& h) {
        h.strategy_entry("Twin", true, omitted, omitted, 21);
        h.strategy_entry("Twin", true, omitted, omitted, 41);
    }, {}, 0);

    // Recorded: The larger second sell left no sell to fill. The position stayed flat.
    ok &= check("L2", base, [](Host& h) {
        h.strategy_entry("Twin", false, omitted, omitted, 21);
        h.strategy_entry("Twin", false, omitted, omitted, 41);
    }, {}, 0);

    // Recorded: Neither buy filled when both sizes cost more than the account held.
    ok &= check("L3", base, [](Host& h) {
        h.strategy_entry("Twin", true, omitted, omitted, 42);
        h.strategy_entry("Twin", true, omitted, omitted, 41);
    }, {}, 0);

    // Recorded: One buy filled at the next open with the second size and comment.
    ok &= check("L4", base, [](Host& h) {
        h.strategy_entry("Twin", true, omitted, omitted, 21, "first");
        h.strategy_entry("Twin", true, omitted, omitted, 36, "second");
    }, {{"Twin", 36, 50, 1, NativePathPhase::Open, "second"}}, 36);

    std::cout << (ok ? "PASS" : "FAIL")
              << " A, C-I, K1-K5, K7-K9, L1-L4: fill ids, sides, sizes, prices, timing and comments, "
                 "bar 1 positions and closed trades; NOT COMPARED: B (same id changes side), "
                 "K6 (allow_entry_in with opposite entry), internal order state\n";
    return ok ? 0 : 1;
}
