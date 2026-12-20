#include "entry_amount_fixture.hpp"

#include <exception>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using entry_amount::bar;
using entry_amount::flat;
using entry_amount::missing;
using Config = source::PineStrategyConfig;

struct Closed {
    const char* entry;
    const char* exit;
    double size, in, out;
    int first, last;
};

struct Open {
    const char* entry;
    double size, in;
    int first;
    const char* comment = nullptr;
};

struct Host final : source::PineStrategyHost {
    using Script = std::function<void(Host&, int)>;
    struct Fill { std::string id; double closed, opened; };
    std::vector<Fill> fills;
    Script script;
    Script after_fill;

    Host(const Config& config, Script orders) : script(std::move(orders)) {
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        if (adapter_.fixture_coof_recalc_active()) {
            if (after_fill) after_fill(*this, pine_bar_index());
        } else {
            script(*this, pine_bar_index());
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back({fill.request().label, fill.closed_units, fill.opened_units});
    }

    void expect_pending(int expected) const {
        const int actual = pending_order_count();
        if (actual != expected)
            throw std::runtime_error("pending: got " + std::to_string(actual)
                                     + ", expected " + std::to_string(expected));
    }

    void check(const std::vector<Bar>& bars, const std::vector<Closed>& closed,
               const std::vector<Open>& open, double position) {
        run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
        if (last_run_status() || !last_error().empty())
            throw std::runtime_error("run failed: " + last_error());
        const auto book = physical_position();
        if (closed_trade_count() != closed.size() || book.lot_count != open.size()
            || book.signed_units != position || live_position_size() != position) {
            throw std::runtime_error("closed/open/position: got " + std::to_string(closed_trade_count())
                + "/" + std::to_string(book.lot_count) + "/" + std::to_string(book.signed_units)
                + ", expected " + std::to_string(closed.size()) + "/" + std::to_string(open.size())
                + "/" + std::to_string(position));
        }
        // Use the ledger id so a liquidation is distinct from a scripted close.
        int i = 0;
        for (const auto& t : closed) {
            const auto trade = get_trade(i);
            const double size = trade.is_long ? trade.qty : -trade.qty;
            if (trade.entry_id != t.entry || trade.exit_id != t.exit || size != t.size
                || trade.entry_price != t.in || trade.exit_price != t.out
                || trade.entry_bar_index != t.first || trade.exit_bar_index != t.last)
                throw std::runtime_error("closed trade " + std::to_string(i) + ": "
                    + trade.entry_id + " -> " + trade.exit_id + ", size " + std::to_string(size)
                    + " at " + std::to_string(trade.entry_price) + " -> "
                    + std::to_string(trade.exit_price) + ", bars "
                    + std::to_string(trade.entry_bar_index) + " -> " + std::to_string(trade.exit_bar_index));
            ++i;
        }
        i = 0;
        for (const auto& t : open) {
            if (open_trade_entry_id(i) != t.entry || open_trade_size(i) != t.size
                || open_trade_entry_price(i) != t.in || open_trade_entry_bar_index(i) != t.first
                || (t.comment && open_trade_entry_comment(i) != t.comment))
                throw std::runtime_error("open lot " + std::to_string(i) + ": "
                    + open_trade_entry_id(i) + ", size " + std::to_string(open_trade_size(i))
                    + " at " + std::to_string(open_trade_entry_price(i)) + ", bar "
                    + std::to_string(open_trade_entry_bar_index(i)) + ", " + open_trade_entry_comment(i));
            ++i;
        }
    }
};

int failures = 0;

// d is the signed unit of the side under test. Reflect prices about 100.
template<class Test>
void row(const std::string& name, Test test, bool long_only = false) {
    for (double d : {1., -1.}) {
        if (long_only && d < 0) continue;
        try {
            test(d);
        } catch (const std::exception& error) {
            ++failures;
            std::cerr << name << (d > 0 ? "/long: " : "/short: ") << error.what() << '\n';
        }
    }
}

// L spends the old lot and takes the first slot before B asks for one.
// Without the entries the stop trades on the move after the open.
// The isolated control fills are derived from the order rules.
void next_open() {
    struct Case { const char* name; int cap; bool stop, entries; };
    for (Case c : {Case{"open_one", 1, true, true}, Case{"open_two", 2, true, true},
                   Case{"open_exit_only", 1, true, false}, Case{"open_entries_only", 1, false, true}}) {
        row(c.name, [=](double d) {
            Config config;
            config.pyramiding = c.cap;
            Host s(config, [=](Host& h, int i) {
                if (i == 0) h.strategy_entry("held", d < 0);
                if (i != 1) return;
                if (c.stop) h.strategy_exit("X", "held", missing, 100 + 2*d);
                if (c.entries) {
                    h.strategy_entry("L", d > 0);
                    h.strategy_entry("B", d > 0);
                }
            });
            std::vector<Open> lots;
            if (c.entries) lots.push_back({"L", d, 100, 2});
            if (c.cap == 2) lots.push_back({"B", d, 100, 2});
            s.check({flat(0, 100), flat(1, 100), bar(2, 100, 103, 97, 100)},
                    {{"held", c.entries ? "L" : "X", -d, 100, c.entries ? 100 : 100 + 2*d, 1, 2}},
                    lots, c.entries ? c.cap*d : 0);
        });
    }
}

// Cancelling the bracket restores the held unit for sizing. The named
// close still goes first, so both units of the opposite entry open.
// The lot assignment is derived from the order rules.
void cancel_bracket() {
    for (bool recalc : {true, false}) {
        row(recalc ? "cancel_recalc" : "cancel_plain", [=](double d) {
            Config config;
            config.process_orders_on_close = true;
            config.calc_on_order_fills = recalc;
            Host s(config, [=](Host& h, int i) {
                if (i == 0) h.strategy_entry("held", d > 0);
                if (i == 1) h.strategy_exit("X", "held", 100 + 5*d, 100 - 5*d);
                if (i != 2) return;
                h.strategy_close("held");
                h.strategy_cancel("X");
                h.strategy_entry("R", d < 0, missing, missing, 1);
            });
            s.check({flat(0, 100), flat(1, 100), flat(2, 100 + d), bar(3, 100 + d, 106, 94, 100)},
                    {{"held", "Close entry(s) order held", d, 100, 100 + d, 0, 2}},
                    {{"R", -2*d, 100 + d, 2}}, -2*d);
        });
    }
}

// R turns the position, A trades on the original side. Buys always go
// first. After R then A the stop can spend the last unit, but the limit
// loses its owner. An earlier bracket sleeps when R spends the held lot.
// The other permutations and the mirrored lot order are derived from the order rules.
void closing_priority() {
    for (std::string calls : {"RAX", "RXA", "XRA", "ARX", "AXR", "XAR"}) {
        for (bool stop : {true, false}) {
            row("close_" + calls + (stop ? "_stop" : "_limit"), [=](double d) {
                Config config;
                config.process_orders_on_close = true;
                config.pyramiding = 2;
                Host s(config, [=](Host& h, int i) {
                    if (i == 0) h.strategy_entry("held", d > 0);
                    if (i != 1) return;
                    for (char call : calls) {
                        if (call == 'R') h.strategy_entry("R", d < 0);
                        if (call == 'A') h.strategy_entry("A", d > 0);
                        if (call == 'X')
                            h.strategy_exit("X", "held", stop ? 100 + 5*d : 100,
                                            stop ? 100 : 100 - 5*d);
                    }
                });
                const bool reverse_first = calls.find('R') < calls.find('A');
                const bool stopped = calls == "RAX" && stop;
                std::vector<Closed> trades{{"held", "R", d, 100 - d, 100, 0, 1}};
                std::vector<Open> lots;
                if (d > 0) {
                    trades.push_back({"A", "R", 1, 100, 100, 1, 1});
                    if (stopped) trades.push_back({"A", "X", 1, 100, 100, 1, 1});
                } else {
                    // The buy stop follows the buy market, before A sells.
                    trades.push_back({"R", "A", 1, 100, 100, 1, 1});
                    if (stopped) trades.push_back({"X", "A", 1, 100, 100, 1, 1});
                }
                const double left = stopped ? 0 : reverse_first ? d : -d;
                if (left) lots.push_back({reverse_first ? "A" : "R", left, 100, 1});
                s.check({flat(0, 100 - d), flat(1, 100)}, trades, lots, left);
                if (s.fills.size() != (stopped ? 4u : 3u)
                    || s.fills[1].id != (d > 0 ? "A" : "R")
                    || s.fills[stopped && d < 0 ? 3 : 2].id != (d > 0 ? "R" : "A"))
                    throw std::runtime_error("expected the market buy before the market sell");
            });
        }
    }
}

// The call sizes ten at 90. The gap leaves the buy working at 100.
// At 80 equity is 700 against 800 required: sell four, keep six.
// The quantities and prices are derived from the order rules.
void equity_limit() {
    row("equity_gap_limit", [](double) {
        Config config;
        config.initial_capital = 900;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        config.margin_long = 100;
        Host s(config, [](Host& h, int i) {
            if (i == 0) h.strategy_entry("L", true, 100);
        });
        s.check({flat(0, 90), bar(1, 105, 106, 80, 95)},
                {{"L", "Close position order", 4, 100, 80, 1, 1}}, {{"L", 6, 100, 1}}, 6);
    }, true);
}

// The forbidden side can only close. Both stops have already been
// collected, so the second one opens its full size under its own comment.
void restricted_stops() {
    for (double size : {1., 3.}) {
        row(size == 1 ? "stop_pair_one" : "stop_pair_three", [=](double d) {
            const double price = 100 - 2*d;
            Host s({}, [=](Host& h, int i) {
                h.set_pine_risk_direction(d > 0 ? 1 : -1);
                if (i == 0) h.strategy_entry("held", d > 0, missing, missing, size);
                if (i != 1) return;
                h.strategy_entry("R", d < 0, missing, price, 1, "turn");
                h.strategy_exit("X", "held", missing, price, missing, missing, missing,
                                missing, "whole stop");
            });
            s.check({flat(0, 100), flat(1, 100), bar(2, 100, 103, 97, 100)},
                    {{"held", "R", size*d, 100, price, 1, 2}},
                    {{"X", -size*d, price, 2, "whole stop"}}, -size*d);
        });
    }
}

// At 108 the best is 110 and the old stop is 106. Changing size,
// adding a distant stop or taking a slice does not erase that best.
// Changing the start waits for 109; cancelling starts again at 108.
// Exit bars and levels below are derived from the order rules.
void trail_reissues() {
    enum Change { Same, Wider, Partial, Quantity, Beside, Price, Points, Cancel, Moving };
    struct Case { const char* name; Change change; int last; double level; };
    const Case cases[] = {
        {"trail_same", Same, 2, 106},
        {"trail_wider", Wider, 3, 103},
        {"trail_after_close", Partial, 3, 103},
        {"trail_quantity", Quantity, 2, 106},
        {"trail_beside_stop", Beside, 2, 106},
        {"trail_price", Price, 5, 105},
        {"trail_points", Points, 5, 105},
        {"trail_cancel", Cancel, 3, 104},
        // Offsets 4, 7, 9, 8: the retreat to 102 on bar 3 is still safe.
        {"trail_moving", Moving, 4, 102},
    };
    for (Case c : cases) {
        row(c.name, [=](double d) {
            const auto price = [=](double p) { return 100 + d*(p - 100); };
            Config config;
            config.process_orders_on_close = true;
            Host s(config, [=](Host& h, int i) {
                if (i == 0) h.strategy_entry("H", d > 0, missing, missing, 2);
                if (i > (c.change == Moving ? 3 : 1)) return;
                if (i == 1 && c.change == Partial) h.strategy_close("H", {}, 1);
                if (i == 1 && c.change == Cancel) h.strategy_cancel("T");
                const double offsets[] = {4, 7, 9, 8};
                const double offset = c.change == Moving ? offsets[i]
                    : i && (c.change == Wider || c.change == Partial) ? 7 : 4;
                const bool relative = c.change == Points;
                const double start = i && (relative || c.change == Price) ? 9 : 5;
                h.strategy_exit("T", "H", missing, i && c.change == Beside ? price(95) : missing,
                                relative ? start : missing, offset, relative ? missing : price(100 + start),
                                missing, {}, i && c.change == Quantity ? 1 : missing);
            });
            std::vector<Closed> trades;
            if (c.change == Partial)
                trades.push_back({"H", "Close entry(s) order H", d, 100, price(108), 0, 1});
            const bool keep = c.change == Quantity;
            const double size = keep || c.change == Partial ? d : 2*d;
            trades.push_back({"H", "T", size, 100, price(c.level), 0, c.last});
            std::vector<Open> lots;
            if (keep) lots.push_back({"H", d, 100, 0});
            s.check({flat(0, 100),
                     d > 0 ? bar(1, 100, 110, 100, 108) : bar(1, 100, 100, 90, 92),
                     d > 0 ? bar(2, 108, 108, 105, 107) : bar(2, 92, 95, 92, 93),
                     d > 0 ? bar(3, 107, 107, 102, 104) : bar(3, 93, 98, 93, 96),
                     d > 0 ? bar(4, 104, 104, 99, 100) : bar(4, 96, 101, 96, 100),
                     d > 0 ? bar(5, 100, 109, 100, 104) : bar(5, 100, 100, 91, 96)},
                    trades, lots, keep ? d : 0);
        });
    }
}

void stop_capacity() {
    // A rejected add has no child either. The limit can turn the book
    // without leaving a stop behind to turn it back.
    row("full_then_limit", [](double d) {
        Host s({}, [=](Host& h, int i) {
            if (i == 0) h.strategy_entry("H", d > 0);
            if (i != 1) return;
            h.strategy_entry("P", d > 0, missing, 100 + d, 1);
            h.strategy_exit("X", "P", 100 + 4*d, missing);
            h.expect_pending(0);
            h.strategy_entry("B", d < 0, 100 - d, missing, 1);
        });
        s.check({flat(0, 100), flat(1, 100), bar(2, 100, 102, 98, 100)},
                {{"H", "B", d, 100, 100, 1, 2}}, {{"B", -d, 100, 2}}, -d);
        s.expect_pending(0);
    });

    // A limit does not spend the position at the call. Both orders
    // therefore carry two units and the later stop gets no second cap.
    row("limit_then_stop", [](double d) {
        Host s({}, [=](Host& h, int i) {
            if (i == 0) h.strategy_entry("H", d < 0);
            if (i != 1) return;
            h.strategy_entry("L", d > 0, 100 + d, missing, 1);
            h.strategy_entry("P", d > 0, missing, 100 + 2*d, 1);
            h.expect_pending(2);
        });
        s.check({flat(0, 100), flat(1, 100), bar(2, 100, 103, 97, 100)},
                {{"H", "L", -d, 100, 100, 1, 2}},
                {{"L", d, 100, 2}, {"P", 2*d, 100 + 2*d, 2}}, 3*d);
    });

    // Neither closing nor reversing A later can bring S into existence.
    for (bool turn : {false, true}) {
        row(turn ? "slot_then_turn" : "slot_then_close", [=](double d) {
            Config config;
            config.process_orders_on_close = true;
            config.margin_long = config.margin_short = 0;
            Host s(config, [=](Host& h, int i) {
                if (i == 0) {
                    h.strategy_entry("A", d > 0);
                    h.strategy_entry("S", d > 0, missing, 100 + d);
                    h.expect_pending(1);
                }
                if (i != 1) return;
                h.expect_pending(0);
                if (turn) h.strategy_entry("R", d < 0);
                else h.strategy_close("A");
            });
            std::vector<Open> lots;
            if (turn) lots.push_back({"R", -d, 100, 1});
            s.check({flat(0, 100), flat(1, 100), bar(2, 100, 102, 98, 100)},
                    {{"A", turn ? "R" : "Close entry(s) order A", d, 100, 100, 0, 1}},
                    lots, turn ? -d : 0);
        });
    }

    // M consumes the slot even with an implicit money size. Its three
    // units at 100 are derived from the order rules.
    for (bool cash : {false, true}) {
        row(cash ? "slot_cash" : "slot_equity", [=](double d) {
            Config config;
            config.process_orders_on_close = true;
            config.initial_capital = 10000;
            config.default_qty_type = static_cast<int>(cash ? QtyType::CASH : QtyType::PERCENT_OF_EQUITY);
            config.default_qty_value = cash ? 300 : 3;
            Host s(config, [=](Host& h, int i) {
                if (i != 0) return;
                h.strategy_entry("M", d > 0);
                h.strategy_entry("P", d > 0, missing, 100 + d);
                h.expect_pending(1);
            });
            s.check({flat(0, 100), bar(1, 100, 102, 98, 100)}, {}, {{"M", 3*d, 100, 0}}, 3*d);
        });
    }

    // A market order cannot cancel its priced neighbour. With two
    // occupied slots neither order is accepted in the first place.
    for (bool full : {false, true}) {
        row(full ? "two_occupied" : "market_outside_group", [=](double d) {
            Config config;
            config.process_orders_on_close = true;
            config.pyramiding = 2;
            Host s(config, [=](Host& h, int i) {
                if (full && i == 0) {
                    h.strategy_entry("A", d > 0);
                    h.strategy_entry("B", d > 0);
                }
                if (i != 1) return;
                h.strategy_entry("M", d > 0, missing, missing, 1, {}, "pair", 1);
                h.strategy_entry("P", d > 0, missing, 100 + d, 1, {}, "pair", 1);
                h.expect_pending(full ? 0 : 2);
            });
            const std::vector<Bar> bars{flat(0, 100), flat(1, 100), bar(2, 100, 102, 98, 100)};
            if (full) s.check(bars, {}, {{"A", d, 100, 0}, {"B", d, 100, 0}}, 2*d);
            else s.check(bars, {}, {{"M", d, 100, 1}, {"P", d, 100 + d, 2}}, 2*d);
        });
    }

    // Unlike L above, the market reversal occupies the only slot now.
    row("market_then_stop", [](double d) {
        Host s({}, [=](Host& h, int i) {
            if (i == 0) h.strategy_entry("H", d < 0);
            if (i != 1) return;
            h.strategy_entry("M", d > 0);
            h.strategy_entry("P", d > 0, missing, 100 + d);
            h.expect_pending(1);
        });
        s.check({flat(0, 100), flat(1, 100), bar(2, 100, 102, 98, 100)},
                {{"H", "M", -d, 100, 100, 1, 2}}, {{"M", d, 100, 2}}, d);
    });
}

// After the first stop, enter the other way at the adverse extreme.
// Its stop on the rebound sends the last entry, which fills at the next
// extreme. Prices including the one-tick slips are derived from the order rules.
void stop_replies() {
    {
        for (bool risk : {false, true}) {
            const std::string name = "reply_first";
            row(name + (risk ? "_risk" : "_plain"), [=](double d) {
                Config config;
                config.calc_on_order_fills = true;
                config.process_orders_on_close = false;
                config.slippage = 1;
                Host s(config, [=](Host& h, int i) {
                    if (i == 0) {
                        if (risk) h.set_pine_risk_max_intraday_loss(100000, false);
                        h.strategy_entry("A", d > 0);
                        h.strategy_exit("XA", "A", missing, 100 - 2*d);
                    }
                    if (i != 2 || h.live_position_size() != 0) return;
                    if (h.closed_trade_count() == 1) {
                        h.strategy_entry("B", d < 0);
                        h.strategy_exit("XB", "B", missing, 100);
                    } else if (h.closed_trade_count() == 2) {
                        h.strategy_entry("C", d > 0);
                    }
                });
                s.after_fill = s.script;
                const bool low_first = d > 0;
                const double turn = 100 - 4*d;
                const double last = 100 + 6*d;
                s.check({flat(0, 100), flat(1, 100),
                         bar(2, 100, low_first ? 106 : 104, low_first ? 96 : 94, 100 + 2*d)},
                        {{"A", "XA", d, 100 + d, 100 - 3*d, 1, 2},
                         {"B", "XB", -d, turn - d, 100 + d, 2, 2}},
                        {{"C", d, last + d, 2}}, d);
            });
        }
    }
}

// The two tickets cost two each. At the turn, 1013 - 10 - 4 = 999
// against 1000 required. One more favourable tick clears the shortage;
// at the extreme the account instead cuts four before the closing read.
// These amounts are derived from the order rules.
void commission_turn() {
    for (bool recover : {true, false}) {
        row(recover ? "fee_recovery" : "fee_extreme", [=](double d) {
            const double start = 100 - d;
            const double end = recover ? 100 + d : 100;
            Config config;
            config.initial_capital = 1013;
            config.margin_long = config.margin_short = 1;
            config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
            config.commission_value = 2;
            Host s(config, [=](Host& h, int i) {
                if (i == 0) h.strategy_entry("H", d < 0, missing, missing, 10);
                if (i == 1) h.strategy_entry("R", d > 0, missing, 100, 1000);
                if (i == 2 && h.closed_trade_count() != (recover ? 1u : 2u))
                    throw std::runtime_error("wrong trade count before the closing round");
            });
            std::vector<Closed> trades{{"H", "R", -10*d, start, 100, 1, 2}};
            if (!recover) trades.push_back({"R", "Close position order", 4*d, 100, 100, 2, 2});
            const double left = (recover ? 1000 : 996)*d;
            s.check({flat(0, start), flat(1, start),
                     bar(2, start, d > 0 ? end : start, d > 0 ? start : end, end)},
                    trades, {{"R", left, 100, 2}}, left);
        });
    }
}

// On the walk up, the profit at 102 beats the account at 103.
// Without it the bare extreme sizes the sale; only the sale price slips.
// A stop exactly at the high still gets that look. Sizes and mirrored
// prices are derived from the order rules.
void margin_walk() {
    enum Path { Profit, Inside, Extreme };
    struct Case { const char* name; Path path; };
    for (Case c : {Case{"profit_first", Profit}, Case{"call_inside", Inside},
                   Case{"call_extreme", Extreme}}) {
        row(c.name, [=](double d) {
            const bool profit = c.path == Profit;
            const double stop = 100 + (c.path == Extreme ? 3 : 1)*d;
            Config config;
            config.margin_long = config.margin_short = 4;
            config.slippage = profit ? 0 : 1;
            config.initial_capital = profit ? 41 : c.path == Inside ? 51 : d > 0 ? 91 : 88;
            Host s(config, [=](Host& h, int i) {
                if (i == 0) h.strategy_entry("H", d < 0, missing, missing, 10);
                if (i != 1) return;
                h.strategy_entry("R", d > 0, missing, stop, 10);
                if (profit) h.strategy_exit("take", "R", 100 + 2*d, missing);
            });
            s.set_path_order(d > 0 ? 1 : 2); // high first; low first for the mirror
            const double fill = stop + d*config.slippage;
            std::vector<Open> lots;
            if (!profit) lots.push_back({"R", 2*d, fill, 2});
            s.check({flat(0, 100), flat(1, 100),
                     d > 0 ? bar(2, 100, 103, 98, 100) : bar(2, 100, 102, 97, 100)},
                    {{"H", "R", -10*d, 100 - d*config.slippage, fill, 1, 2},
                     {"R", profit ? "take" : "Close position order", (profit ? 10 : 8)*d,
                      fill, 100 + 2*d, 2, 2}},
                    lots, profit ? 0 : 2*d);
        });
    }

    // The gap passes the limit. The return through 101 books 101, not
    // 102. At 100 the account is short 19; only its sale slips to 99.
    // The trade sizes and prices are derived from the order rules.
    row("call_limit", [](double d) {
        Config config;
        config.initial_capital = 111;
        config.margin_long = d > 0 ? 10 : 0;
        config.margin_short = d > 0 ? 0 : 10;
        config.slippage = 1;
        Host s(config, [=](Host& h, int i) {
            if (i == 0) h.strategy_entry("H", d < 0, missing, missing, 10);
            if (i == 1) h.strategy_entry("L", d > 0, 100 + d, missing, 10);
        });
        s.check({flat(0, 100), flat(1, 100),
                 d > 0 ? bar(2, 103, 104, 100, 100) : bar(2, 97, 100, 96, 100)},
                {{"H", "L", -10*d, 100 - d, 100 + d, 1, 2},
                 {"L", "Close position order", 4*d, 100 + d, 100 - d, 2, 2}},
                {{"L", 6*d, 100 + d, 2}}, 6*d);
    });
}

// A half-close on an earlier bar leaves two to pay for at the turn.
// The six-unit sale opens four, not six (derived from the order rules).
void fifo_turn() {
    row("fifo_half_turn", [](double d) {
        Config config;
        config.process_orders_on_close = true;
        config.calc_on_order_fills = true;
        config.close_entries_rule_any = false;
        Host s(config, [=](Host& h, int i) {
            if (i == 0) h.strategy_entry("H", d > 0, missing, missing, 4);
            if (i == 1) h.strategy_close("H", {}, missing, 50);
            if (i == 2) h.strategy_entry("R", d < 0, 100 + 4*d, missing, 4);
        });
        s.check({flat(0, 100), flat(1, 100 + 2*d), flat(2, 100),
                 d > 0 ? bar(3, 100, 105, 99, 101) : bar(3, 100, 101, 95, 99)},
                {{"H", "Close entry(s) order H", 2*d, 100, 100 + 2*d, 0, 1},
                 {"H", "R", 2*d, 100, 100 + 4*d, 0, 3}},
                {{"R", -4*d, 100 + 4*d, 3}}, -4*d);
        if (s.fills.size() != 3 || s.fills.back().id != "R"
            || s.fills.back().closed != 2 || s.fills.back().opened != -4*d)
            throw std::runtime_error("expected one six-unit turn: two closed, four opened");
    });
}

void closing_turns() {
    // The two named closes use different call sites. Each spends its
    // own unit, leaving only the new unit to trade on the other side.
    // The split between closing orders is derived from the order rules.
    row("two_named_closes", [](double d) {
        Config config;
        config.pyramiding = 2;
        config.process_orders_on_close = true;
        Host s(config, [=](Host& h, int i) {
            if (i == 0) h.strategy_entry("A", d > 0);
            if (i == 1) h.strategy_entry("B", d > 0);
            if (i != 2) return;
            h.strategy_close("A", {}, missing, missing, false, 1);
            h.strategy_close("B", {}, missing, missing, false, 2);
            h.strategy_entry("R", d < 0);
        });
        s.check({flat(0, 100), flat(1, 100 + d), flat(2, 100 + 2*d)},
                {{"A", "Close entry(s) order A", d, 100, 100 + 2*d, 0, 2},
                 {"B", "Close entry(s) order B", d, 100 + d, 100 + 2*d, 1, 2}},
                {{"R", -d, 100 + 2*d, 2}}, -d);
    });

    // If R has already spent H, neither named close can spend it again.
    // The order of these calls is derived from the order rules.
    row("turn_then_closes", [](double d) {
        Config config;
        config.process_orders_on_close = true;
        Host s(config, [=](Host& h, int i) {
            if (i == 0) h.strategy_entry("H", d > 0);
            if (i != 1) return;
            h.strategy_entry("R", d < 0);
            h.strategy_close("H", {}, missing, missing, false, 1);
            h.strategy_close("H", {}, missing, missing, false, 2);
        });
        s.check({flat(0, 100), flat(1, 100 + d)},
                {{"H", "R", d, 100, 100 + d, 0, 1}}, {{"R", -d, 100 + d, 1}}, -d);
    });

    // The profit distance starts at the slipped turn, not the old lot
    // or the close. Only one of the two new units belongs to X.
    // The levels are derived from the order rules.
    row("turn_relative_slice", [](double d) {
        Config config;
        config.process_orders_on_close = true;
        config.slippage = 1;
        Host s(config, [=](Host& h, int i) {
            if (i == 0) h.strategy_entry("H", d > 0);
            if (i != 1) return;
            h.strategy_entry("R", d < 0, missing, missing, 2);
            h.strategy_exit("X", "R", missing, missing, missing, missing, missing,
                            missing, {}, 1, {}, 3);
        });
        s.check({flat(0, 100), flat(1, 100),
                 d > 0 ? bar(2, 100, 101, 95, 100) : bar(2, 100, 105, 99, 100)},
                {{"H", "R", d, 100 + d, 100 - d, 0, 1},
                 {"R", "X", -d, 100 - d, 100 - 4*d, 1, 2}},
                {{"R", -d, 100 - d, 1}}, -d);
    });
}
} // namespace

int main() {
    next_open();
    cancel_bracket();
    closing_priority();
    equity_limit();
    restricted_stops();
    trail_reissues();
    stop_capacity();
    stop_replies();
    commission_turn();
    margin_walk();
    fifo_turn();
    closing_turns();
    return failures ? 1 : 0;
}
