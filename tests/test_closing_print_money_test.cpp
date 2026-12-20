#include "entry_amount_fixture.hpp"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <initializer_list>
#include <set>
#include <tuple>

namespace {
using namespace entry_amount;

// Derived, not measured: 20 ticks of 0.25 move a market fill by 5.
// 5000 / 100 buys 50 units. At 105, 47.5 costs 4987.50 and the next
// quarter unit would cost 5013.75 in total.
constexpr double kCapital = 5'000;
constexpr double kClose = 100;
constexpr double kBuy = 105;
constexpr double kSell = 95;
constexpr double kCloseUnits = 50;
constexpr double kBuyUnits = 47.5;

struct Row {
    const char* name;
    void (*submit)(Host&);
    double before, after;
    double fill_price = missing;
    double margin = 100;
};

class Book final : public Host {
public:
    explicit Book(const Row& r) : Host(Amount::Fixed, true, 1, r.margin), row(r) {
        auto config = fixture_configuration();
        config.initial_capital = kCapital;
        config.commission_value = 0;
        config.slippage = 20;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(0.25);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 0.25);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0 && row.before < 0)
            strategy_entry("seed", false, missing, missing, -row.before);
        if (last_bar != 1) return;
        held = live_position_size();
        equity = native_marked_equity(kClose);
        row.submit(*this);
    }

    const Row& row;
    double held = missing, equity = missing;
};

bool check(const Row& row) {
    Book book(row);
    // The seed sells at 100, so the turn has the same equity as a flat buy.
    // A refused buy must not wait for the cheaper open on the last bar.
    const bool done = book.completed({flat(0, kBuy), flat(1, kClose), flat(2, 90)});
    if (!done || book.held != row.before || book.equity != kCapital) {
        std::fprintf(stderr, "%s NOT COMPARED: completed %d/1 error '%s'/'' held %g/%g "
                     "equity %g/%g\n", row.name, int(done), book.last_error().c_str(),
                     book.held, row.before, book.equity, kCapital);
        return false;
    }

    // Each run has at most one fill, including the seed on the refused turn.
    const std::size_t count = std::isfinite(row.fill_price);
    if (book.fills.size() != count || book.live_position_size() != row.after
        || book.pending_order_count() != 0) {
        std::fprintf(stderr, "%s FAIL: fills %zu/%zu position %g/%g pending %d/0; "
                     "fill details NOT COMPARED\n", row.name, book.fills.size(), count,
                     book.live_position_size(), row.after, book.pending_order_count());
        return false;
    }
    if (!count) return true;
    const auto& fill = book.fills.front();
    const char* id = row.before == 0 ? "test" : "seed";
    const int bar_index = row.before == 0 ? 1 : 0;
    const bool at_close = fill.at_close(ClosePoint::AfterCalculation);
    if (fill.id == id && fill.bar == bar_index && at_close && fill.price == row.fill_price
        && fill.opened == row.after && fill.closed == 0) return true;
    std::fprintf(stderr, "%s FAIL: id %s/%s bar %d/%d at close %d/1 price %.17g/%g "
                 "opened %g/%g closed %g/0\n", row.name, fill.id.c_str(), id, fill.bar,
                 bar_index, int(at_close), fill.price, row.fill_price, fill.opened,
                 row.after, fill.closed);
    return false;
}

void market_buy(Host& book) {
    book.strategy_entry("test", true, missing, missing, kCloseUnits);
}

enum class Schedule { Close, AfterFills, History };

class LiveBook final : public Host {
public:
    using Script = void (*)(Host&, source::PineStrategyConfig&);

    LiveBook(int ticks, bool on_close, Schedule schedule, Script script, bool any = false)
        : Host(Amount::Fixed, on_close), script_(script) {
        auto config = fixture_configuration();
        config.slippage = ticks;
        config.close_entries_rule_any = any;
        config.calc_on_order_fills = schedule == Schedule::AfterFills;
        config.calc_on_every_history_tick = schedule == Schedule::History;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        configure_pine_strategy(config);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        // On the four-point history walk, send only at the closing calculation.
        if (config_.calc_on_every_history_tick && !scheduler_.is_last_tick()) return;
        script_(*this, config_);
    }

private:
    Script script_;
};

struct ExpectedFill {
    int bar;
    NativePathPhase phase;
    double price;
};

bool check_live(const char* name, int ticks, bool on_close, LiveBook::Script script,
                std::initializer_list<ExpectedFill> expected, Schedule schedule = Schedule::Close) {
    LiveBook book(ticks, on_close, schedule, script);
    const bool done = book.completed({bar(0, 99, 101, 98, 100), bar(1, 98, 102, 97, 101),
                                      bar(2, 104, 106, 103, 105)});
    if (!done || book.fills.size() != expected.size()) {
        std::fprintf(stderr, "%s NOT COMPARED: completed %d/1 error '%s'/'' fills %zu/%zu\n",
                     name, int(done), book.last_error().c_str(), book.fills.size(), expected.size());
        return false;
    }
    std::size_t i = 0;
    for (const auto& want : expected) {
        const auto& fill = book.fills[i++];
        if (fill.bar == want.bar && fill.phase == want.phase && fill.price == want.price
            && fill.opened == (i == 1 ? 5 : 0) && fill.closed == (i == 1 ? 0 : 5)) continue;
        std::fprintf(stderr, "%s FAIL: fill %zu bar %d/%d phase %d/%d price %.17g/%g "
                     "opened %g closed %g\n", name, i, fill.bar, want.bar, int(fill.phase),
                     int(want.phase), fill.price, want.price, fill.opened, fill.closed);
        return false;
    }
    return true;
}

void close_three_lots(Host& b, source::PineStrategyConfig& config) {
    if (b.last_bar == 0) {
        b.strategy_entry("a", true, missing, missing, 4);
        b.strategy_entry("b", true, missing, missing, 2);
    }
    if (b.last_bar == 1) b.strategy_entry("a", true, missing, missing, 1);
    if (b.last_bar == 2) {
        config.close_entries_rule_any = !config.close_entries_rule_any;
        b.strategy_close_all();
    }
}

void close_half(Host& b, source::PineStrategyConfig& config) {
    if (b.last_bar == 0) b.strategy_entry("a", true, missing, missing, 8);
    // Two written closes: two sites, so two orders.
    if (b.last_bar == 1) b.strategy_close("a", "", 4, missing, false, 1);
    if (b.last_bar == 2) {
        config.close_entries_rule_any = !config.close_entries_rule_any;
        b.strategy_close("a", "", missing, 50, false, 2);
    }
}

using ClosingFills = std::multiset<std::tuple<int, double, double>>;
using ClosedRows = std::multiset<std::tuple<double, double, double>>;

bool check_close_rule(const char* name, bool any, LiveBook::Script script,
                      const ClosingFills& fills, const ClosedRows& rows, double left) {
    LiveBook book(0, false, Schedule::Close, script, any);
    const bool done = book.completed({bar(0, 99, 101, 98, 100), bar(1, 98, 102, 97, 101),
                                      bar(2, 104, 106, 103, 105), bar(3, 106, 108, 105, 107)});
    ClosingFills actual;
    for (const auto& fill : book.fills)
        if (fill.closed) actual.emplace(fill.bar, fill.price, fill.closed);
    ClosedRows trades;
    for (std::size_t i = 0; i < book.closed_trade_count(); ++i) {
        const auto trade = book.closed_trade(i);
        trades.emplace(trade.entry_price, trade.exit_price, trade.qty);
    }
    if (done && actual == fills && trades == rows && book.live_position_size() == left) return true;
    std::fprintf(stderr, "%s FAIL: error '%s' closing fills %zu/%zu rows %zu/%zu left %g/%g\n",
                 name, book.last_error().c_str(), actual.size(), fills.size(), trades.size(),
                 rows.size(), book.live_position_size(), left);
    return false;
}

void enter_then_close(Host& b) {
    if (b.last_bar == 0) b.entry("test", true);
    else if (b.live_position_size() > 0) b.strategy_close("test");
}
} // namespace

int main() {
    // Recorded on TradingView: with orders on close the closing print is money-tested
    // at the price the order trades at, slippage included; a limit has none.
    // The numbers are derived.
    bool ok = check({"market entry sized at close", market_buy, 0, 0});

    // Recorded on TradingView: with orders on close the closing print is money-tested
    // at the price the order trades at, slippage included; a limit has none.
    // The numbers are derived.
    ok &= check({"market order sized at close", [](Host& b) {
        b.strategy_order("test", true, kCloseUnits);
    }, 0, 0});

    // Recorded on TradingView: with orders on close the closing print is money-tested
    // at the price the order trades at, slippage included; a limit has none.
    // The numbers are derived.
    ok &= check({"market entry sized at buy price", [](Host& b) {
        b.strategy_entry("test", true, missing, missing, kBuyUnits);
    }, 0, kBuyUnits, kBuy});

    // Recorded on TradingView: with orders on close the closing print is money-tested
    // at the price the order trades at, slippage included; a limit has none.
    // The numbers are derived.
    ok &= check({"turn from short", market_buy, -1, -1, kClose});

    // Recorded on TradingView: with orders on close the closing print is money-tested
    // at the price the order trades at, slippage included; a limit has none.
    // The numbers are derived.
    ok &= check({"stop at close", [](Host& b) {
        b.strategy_entry("test", true, missing, kClose, kCloseUnits);
    }, 0, 0});

    // Recorded on TradingView: with orders on close the closing print is money-tested
    // at the price the order trades at, slippage included; a limit has none.
    // The numbers are derived.
    ok &= check({"limit at close", [](Host& b) {
        b.strategy_entry("test", true, kClose, missing, kCloseUnits);
    }, 0, kCloseUnits, kClose});

    // Isolate the slipped sell at the close from liquidation on the next open.
    ok &= check({"market short sized at close", [](Host& b) {
        b.strategy_entry("test", false, missing, missing, kCloseUnits);
    }, 0, -kCloseUnits, kSell, 0});

    // Rule 13: the next open uses the new three ticks, 98 + 3 * 0.25 = 98.75.
    ok &= check_live("raise slippage before entry", 0, false, [](Host& b, auto& config) {
        if (b.last_bar != 0) return;
        config.slippage = 3;
        b.entry("test", true);
    }, {{1, NativePathPhase::Open, 98.75}});

    // Rule 13: bar 1 tops out at 102, so the stop pays the new rate at 104 + 0 * 0.25 = 104.
    ok &= check_live("clear slippage while stop waits", 3, false, [](Host& b, auto& config) {
        if (b.last_bar == 0) b.entry("test", true, missing, 104);
        if (b.last_bar == 1) config.slippage = 0;
    }, {{2, NativePathPhase::Open, 104}});

    // Rule 13: limits ignore the three live ticks, so 98 + 0 * 0.25 = 98.
    ok &= check_live("limit ignores live slippage", 0, false, [](Host& b, auto& config) {
        if (b.last_bar != 0) return;
        config.slippage = 3;
        b.entry("test", true, 98);
    }, {{1, NativePathPhase::Open, 98}});

    // expectation corrected: bar 0's close at 100 -> bar 1's open at 98, because the run keeps the on-close switch it began with
    // Host contract, the run keeps the on-close switch it began with:
    // off through both writes, buy at open 98 + 0 * 0.25 = 98, sell at open 104 - 0 * 0.25 = 104.
    ok &= check_live("turn orders on close on then off", 0, false, [](Host& b, auto& config) {
        if (b.last_bar == 0) {
            config.process_orders_on_close = true;
            b.entry("test", true);
        }
        if (b.last_bar == 1) {
            config.process_orders_on_close = false;
            b.strategy_close("test");
        }
    }, {{1, NativePathPhase::Open, 98}, {2, NativePathPhase::Open, 104}});

    // Host contract, the run keeps the on-close switch it began with:
    // off, buy at open 98 + 0 * 0.25 = 98, close by id at open 104 - 0 * 0.25 = 104.
    ok &= check_live("turn orders on close on before entry and close", 0, false, [](Host& b, auto& config) {
        if (b.last_bar == 0) {
            config.process_orders_on_close = true;
            b.entry("test", true);
        }
        if (b.last_bar == 1) b.strategy_close("test");
    }, {{1, NativePathPhase::Open, 98}, {2, NativePathPhase::Open, 104}});

    // Host contract, the run keeps the on-close switch it began with:
    // off, buy at open 98 + 0 * 0.25 = 98, close all at open 104 - 0 * 0.25 = 104.
    ok &= check_live("turn orders on close on before entry and close all", 0, false, [](Host& b, auto& config) {
        if (b.last_bar == 0) {
            config.process_orders_on_close = true;
            b.entry("test", true);
        }
        if (b.last_bar == 1) b.strategy_close_all();
    }, {{1, NativePathPhase::Open, 98}, {2, NativePathPhase::Open, 104}});

    // Host contract, the run keeps the on-close switch it began with:
    // on, buy at close 100 + 0 * 0.25 = 100, sell at close 101 - 0 * 0.25 = 101.
    ok &= check_live("turn orders on close off before entry and close", 0, true, [](Host& b, auto& config) {
        if (b.last_bar == 0) {
            config.process_orders_on_close = false;
            b.entry("test", true);
        }
        if (b.last_bar == 1) b.strategy_close("test");
    }, {{0, NativePathPhase::Close, 100}, {1, NativePathPhase::Close, 101}});

    const ClosedRows whole_lots{{98, 106, 4}, {98, 106, 2}, {104, 106, 1}};
    // Host contract, the run keeps the close rule it began with:
    // FIFO closes the lots bought at 98, 98 and 104 in one sale of 4 + 2 + 1 = 7 at 106.
    ok &= check_close_rule("FIFO close all after writing ANY", false, close_three_lots,
                           {{3, 106, 7}}, whole_lots, 0);

    // Host contract, the run keeps the close rule it began with:
    // FIFO sells 4 at 104, then (8 - 4) x 0.5 = 2 at 106, leaving 2.
    ok &= check_close_rule("FIFO half after writing ANY", false, close_half,
                           {{2, 104, 4}, {3, 106, 2}}, {{98, 104, 4}, {98, 106, 2}}, 2);

    // Host contract, the run keeps the close rule it began with:
    // ANY sells the two lots bought at 98 and the one at 104 separately: 4, 2 and 1 at 106.
    ok &= check_close_rule("ANY close all after writing FIFO", true, close_three_lots,
                           {{3, 106, 4}, {3, 106, 2}, {3, 106, 1}}, whole_lots, 0);

    // Host contract, the run keeps the close rule it began with:
    // ANY sells 4 at 104, then 8 x 0.5 = 4 at 106, leaving 0.
    ok &= check_close_rule("ANY half after writing FIFO", true, close_half,
                           {{2, 104, 4}, {3, 106, 4}}, {{98, 104, 4}, {98, 106, 4}}, 0);

    const ExpectedFill declared{0, NativePathPhase::Close, 100.75};
    // Host contract, the run keeps the on-close switch it began with:
    // on with history ticks, buy at bar 0's close 100 + 3 * 0.25 = 100.75.
    ok &= check_live("history ticks with declared orders on close", 3, true, [](Host& b, auto&) {
        if (b.last_bar == 0) b.entry("test", true);
    }, {declared}, Schedule::History);

    // Host contract, the run keeps the on-close switch it began with:
    // on after rewriting the same settings, buy at bar 0's close 100 + 3 * 0.25 = 100.75.
    ok &= check_live("rewrite the declared values", 3, true, [](Host& b, auto& config) {
        if (b.last_bar != 0) return;
        config.slippage = 3;
        config.process_orders_on_close = true;
        b.entry("test", true);
    }, {declared}, Schedule::History);

    // Host contract, each fill asks the live switch: buy at 98 + 0 * 0.25, send at 101, sell at 104 - 0 * 0.25.
    ok &= check_live("turn fill calculations off after entry", 0, false, [](Host& b, auto& config) {
        enter_then_close(b);
        if (b.last_bar == 0) config.calc_on_order_fills = false;
    }, {{1, NativePathPhase::Open, 98}, {2, NativePathPhase::Open, 104}}, Schedule::AfterFills);

    // Host contract, no write: the buy at 98 + 0 * 0.25 earns a calculation, round two sells at 98 - 0 * 0.25.
    ok &= check_live("keep fill calculations on", 0, false, [](Host& b, auto&) {
        enter_then_close(b);
    }, {{1, NativePathPhase::Open, 98}, {1, NativePathPhase::Open, 98}}, Schedule::AfterFills);

    // Host contract, the run's start chooses the trigger: buy at 98 + 0 * 0.25, send at 101, sell at 104 - 0 * 0.25.
    ok &= check_live("enable fill calculations after starting off", 0, false, [](Host& b, auto& config) {
        enter_then_close(b);
        if (b.last_bar == 0) config.calc_on_order_fills = true;
    }, {{1, NativePathPhase::Open, 98}, {2, NativePathPhase::Open, 104}});

    // Host contract, each fill asks the live switch: bar 2 buys at 104 + 0 * 0.25 and round two sells at 104 - 0 * 0.25.
    ok &= check_live("restore fill calculations", 0, false, [](Host& b, auto& config) {
        if (b.last_bar == 0) config.calc_on_order_fills = false;
        if (b.last_bar == 1) {
            b.entry("test", true);
            config.calc_on_order_fills = true;
        }
        if (b.live_position_size() > 0) b.strategy_close("test");
    }, {{2, NativePathPhase::Open, 104}, {2, NativePathPhase::Open, 104}}, Schedule::AfterFills);

    // Rule 13: the buy pays the signed ticks in force at the open, 98 - 2 * 0.25 = 97.5.
    ok &= check_live("negative slippage before entry", 0, false, [](Host& b, auto& config) {
        if (b.last_bar != 0) return;
        config.slippage = -2;
        b.entry("test", true);
    }, {{1, NativePathPhase::Open, 97.5}});

    // Rule 13: bar 1 reaches only 102, so the resting stop pays 104 - 2 * 0.25 = 103.5.
    ok &= check_live("negative slippage while stop waits", 0, false, [](Host& b, auto& config) {
        if (b.last_bar == 0) b.entry("test", true, missing, 104);
        if (b.last_bar == 1) config.slippage = -2;
    }, {{2, NativePathPhase::Open, 103.5}});

    // Rule 13: the limit ignores the live -2 ticks, so 98 + 0 * 0.25 = 98.
    ok &= check_live("limit ignores negative slippage", 0, false, [](Host& b, auto& config) {
        if (b.last_bar != 0) return;
        config.slippage = -2;
        b.entry("test", true, 98);
    }, {{1, NativePathPhase::Open, 98}});
    return ok ? 0 : 1;
}
