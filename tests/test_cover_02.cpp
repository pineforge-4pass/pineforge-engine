#include <pineforge/bar.hpp>
#include <pineforge/pending_order_mirror.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <cstdint>
#include <exception>
#include <functional>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
using Config = source::PineStrategyConfig;
using Bars = std::vector<Bar>;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t start = 1'704'067'200'000;

template<class Actual, class Expected>
void check(const std::string& field, const Actual& actual, const Expected& expected,
           const char* verdict = "FAIL") {
    if (actual == expected) return;
    std::ostringstream message;
    message.precision(17);
    message << verdict << ": " << field << " expected " << expected << ", got " << actual;
    throw std::runtime_error(message.str());
}

Bar flat(double p) { return {p, p, p, p, 1, 0}; }

Config fixed(double capital, double fee = 0) {
    Config c;
    c.initial_capital = capital;
    c.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
    c.commission_value = fee;
    return c;
}

Config equity(double capital) {
    auto c = fixed(capital);
    c.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    c.default_qty_value = 100;
    return c;
}

Config percent(double capital, double share, int places = 1) {
    Config c;
    c.initial_capital = capital;
    c.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    c.default_qty_value = share;
    c.pyramiding = places;
    return c;
}

struct Observation {
    int bar;
    double script, live;
    int closed, lots;
};

struct Slice {
    const char* entry;
    const char* exit;
    double units;
    int from, to;
    double paid = missing, received = missing;
    const char* comment = nullptr;
};

class Book final : public source::PineStrategyHost {
public:
    using Calls = std::function<void(Book&, int)>;
    Book(Config config, Calls calls, double tick = 1, double point = 1, double step = 1)
        : calls_(std::move(calls)) {
        attach_pine_execution_adapter();
        configure_pine_strategy(config);
        if (tick > 0) {
            set_syminfo_timezone("UTC");
            set_syminfo_session("24x7");
            set_syminfo_mintick(tick);
            set_syminfo_pointvalue(point);
        }
        if (step > 0) set_syminfo_metadata("qty_step", step);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        seen.push_back({i, signed_position_size(), live_position_size(),
                        static_cast<int>(closed_trade_count()),
                        static_cast<int>(physical_position().lot_count)});
        calls_(*this, i);
    }

    void enter(const char* id, bool buy, double units = missing) {
        strategy_entry(id, buy, missing, missing, units);
    }
    void share(const char* id, const char* entry, double price, double percent) {
        strategy_exit(id, entry, price, missing, missing, missing, missing, percent);
    }
    void bracket(const char* id, const char* entry, double distance) {
        strategy_exit(id, entry, missing, missing, missing, missing, missing,
                      100, "", missing, "", distance, distance);
    }

    void completed(int bars) const {
        check("run status", last_run_status(), 0, "NOT COMPARED");
        check("run error", last_error(), std::string{}, "NOT COMPARED");
        check("chart bars", script_bars_processed(), bars, "NOT COMPARED");
        check("observations", static_cast<int>(seen.size()), bars, "NOT COMPARED");
        for (int i = 0; i < bars; ++i)
            check("observation index", seen[i].bar, i, "NOT COMPARED");
    }

    void play(Bars bars) {
        for (std::size_t i = 0; i < bars.size(); ++i)
            bars[i].timestamp = (static_cast<std::int64_t>(i) + 1) * 15 * minute;
        run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
        completed(static_cast<int>(bars.size()));
    }

    void position(int bar, double units, int count) const {
        const auto label = "bar " + std::to_string(bar);
        check(label + " script position", seen[bar].script, units);
        check(label + " live position", seen[bar].live, units);
        check(label + " closed count", seen[bar].closed, count);
    }

    void held(int bar, double units) const {
        check("holding on bar " + std::to_string(bar), seen[bar].live, units, "NOT COMPARED");
    }

    void slice(int i, const Slice& want) const {
        const auto label = "trade " + std::to_string(i + 1);
        const Trade t = get_trade(i);
        check(label + " entry", t.entry_id, want.entry);
        if (want.exit) check(label + " exit", closed_trade_exit_id(i), want.exit);
        if (want.comment) check(label + " exit text", t.exit_comment, want.comment);
        check(label + " quantity", t.qty, std::abs(want.units));
        check(label + " long", t.is_long, want.units > 0);
        check(label + " entry bar", t.entry_bar_index, want.from);
        check(label + " exit bar", t.exit_bar_index, want.to);
        if (!std::isnan(want.paid)) check(label + " entry price", t.entry_price, want.paid);
        if (!std::isnan(want.received)) check(label + " exit price", t.exit_price, want.received);
        if (want.from == want.to)
            check(label + " time of exit on entry bar", t.exit_time, t.entry_time);
    }

    void trades(std::initializer_list<Slice> rows) const {
        check("closed count", trade_count(), static_cast<int>(rows.size()), "NOT COMPARED");
        int i = 0;
        for (const Slice& row : rows) {
            try {
                slice(i, row);
            } catch (const std::runtime_error&) {
                if (row.comment && std::string(row.comment) == "Margin call") {
                    std::cerr << "trade exit: index=" << i << " exit id=" << closed_trade_exit_id(i)
                              << " exit comment=" << get_trade(i).exit_comment
                              << " close cause=" << closed_trade_close_cause(i) << '\n';
                }
                throw;
            }
            ++i;
        }
    }

    void flat_end() const {
        check("final position", live_position_size(), 0.0);
        check("open lot count", static_cast<int>(physical_position().lot_count), 0);
    }

    void open_lot(int index, const char* id, int bar, double price, double units) const {
        const auto label = "open lot " + std::to_string(index + 1);
        check(label + " entry", open_trade_entry_id(index), id);
        check(label + " bar", open_trade_entry_bar_index(index), bar);
        check(label + " price", open_trade_entry_price(index), price);
        check(label + " size", open_trade_size(index), units);
    }

    void remaining(const char* id, int bar, double price, double units) const {
        check("open lot count", static_cast<int>(physical_position().lot_count), 1, "NOT COMPARED");
        open_lot(0, id, bar, price, units);
        check("final position", live_position_size(), units);
    }

    std::vector<Observation> seen;
private:
    Calls calls_;
};

void play_minutes(Book& b) {
    Bars bars;
    for (int i = 0; i < 14; ++i)
        bars.push_back({100, 102, 98, 100, 1000, start + i * minute});
    b.run(bars.data(), 14);
    b.completed(14);
}

void minute_trades(const Book& b, std::initializer_list<Slice> rows) {
    b.trades(rows);
    int i = 0;
    for (const auto& row : rows) {
        const Trade t = b.get_trade(i++);
        check("entry time of trade " + std::to_string(i), t.entry_time, start + row.from * minute);
        check("exit time of trade " + std::to_string(i), t.exit_time, start + row.to * minute);
    }
}

void separate_turns(bool reuse, bool short_quarter) {
    const char* seller = reuse ? "F" : "S";
    const char* buyer = reuse ? "F" : "G";
    const int turn = short_quarter ? 8 : 6;
    Config c;
    c.margin_long = c.margin_short = 0;
    Book b(c, [=](Book& s, int i) {
        if (i == 0) s.enter("F", true, 160);
        if (i == 2) s.enter(seller, false, 32);
        if (i == 4) s.share("S50", seller, 99.75, 50);
        if (short_quarter && i == 6) s.share("S25", seller, 99.75, 25);
        if (i == turn) s.enter(buyer, true, 32);
        if (i == turn + 2) s.share("L50", buyer, 100.25, 50);
        if (!short_quarter && i == turn + 4) s.share("L25", buyer, 100.25, 25);
    }, .25);
    play_minutes(b);

    // Rule 10 takes both shares from the original 32.
    const Slice first{"F", nullptr, 160, 1, 3};
    const Slice half{seller, "S50", -16, 3, 5};
    if (short_quarter) {
        minute_trades(b, {first, half, {seller, "S25", -8, 3, 7},
                          {seller, nullptr, -8, 3, 9}, {buyer, "L50", 16, 9, 11}});
    } else {
        minute_trades(b, {first, half, {seller, nullptr, -16, 3, 7},
                          {buyer, "L50", 16, 7, 9}, {buyer, "L25", 8, 7, 11}});
    }
    b.position(0, 0, 0);
    b.position(2, 160, 0);
    b.position(4, -32, 1);
    b.position(6, -16, 2);
    b.position(8, short_quarter ? -8 : 32, 3);
    b.position(10, short_quarter ? 32 : 16, 4);
    for (int i : {12, 13}) b.position(i, short_quarter ? 16 : 8, 5);
}

void batched_turns(bool buy, bool reuse) {
    const int sign = buy ? 1 : -1;
    const char* first = reuse ? "B" : "C";
    Config c;
    c.default_qty_value = 32;
    c.pyramiding = 2;
    c.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    c.commission_value = .25;
    Book b(c, [=](Book& s, int i) {
        if (i == 0) s.enter("L", buy);
        if (i == 2) {
            s.enter("S", !buy);
            s.enter("T", buy);
            s.strategy_close_all();
        }
        if (i == 4) s.enter(first, !buy);
        if (i == 6) s.enter("B", buy);
        if (i == 8) s.share("B50", "B", 100 + sign * .25, 50);
        if (i == 10) s.share("B25", "B", 100 + sign * .25, 25);
    }, .25);
    play_minutes(b);

    // Rules 4:251, 6:294, 7:310 freeze two turns of 64 and a close of 32.
    // Rules 13:463–468, 15:545, 16:552 and 25:841–844 put buys first at the open.
    // The whole close sells the last T or opens a second buy (lines 91–99).
    const char* whole = "Close position order";
    const Slice second = buy ? Slice{"T", "S", 32, 3, 3} : Slice{"S", "T", 32, 3, 3};
    const Slice third = buy ? Slice{"T", whole, 32, 3, 3} : Slice{whole, "T", 32, 3, 3};
    minute_trades(b, {{"L", "S", 32.0 * sign, 1, 3}, second, third,
                      {first, "B", -32.0 * sign, 5, 7},
                      {"B", "B50", 16.0 * sign, 7, 9}, {"B", "B25", 8.0 * sign, 7, 11}});
    b.position(0, 0, 0);
    b.position(2, 32 * sign, 0);
    // Rules 16:564–565 and 23:815 show all three closes before the next call.
    b.position(3, 0, 3);
    b.position(4, 0, 3);
    b.position(6, -32 * sign, 3);
    b.position(8, 32 * sign, 4);
    b.position(10, 16 * sign, 5);
    for (int i : {12, 13}) b.position(i, 8 * sign, 6);
}

void replacing_a_sale(bool restricted) {
    Book b(percent(10000, 2), [=](Book& s, int i) {
        if (i == 0) {
            s.enter("Seed", true, restricted ? 1 : missing);
            s.strategy_exit("Seed exit", "Seed", 110, 80, missing, missing, missing, 100);
        }
        if (i == 2) {
            if (restricted) s.set_pine_risk_direction(1); // Long entries only.
            for (int call = 0; call < 2; ++call) {
                s.enter("First", false);
                s.strategy_exit("First exit", "First", 80, 120, missing, missing, missing, 100);
            }
            s.enter("Last", false);
            s.strategy_exit("Last exit", "Last", 75, 125, missing, missing, missing, 100);
        }
    }, 0, 1, .01);
    Bars bars;
    for (int i = 0; i < 8; ++i) {
        const double p = !restricted && i < 2 ? 99 : 100;
        bars.push_back({p, p + .5, p - .5, p, 1000, (i + 1) * 15 * minute});
    }
    b.run(bars.data(), 8);
    b.completed(8);
    if (restricted) {
        // Rules 4:251–261, 6:294–298 and 5:273–277: the repeat has no closing
        // units left in the book, so it removes the first sale.
        b.held(2, 1);
        b.position(3, 1, 0);
        b.trades({});
        b.remaining("Seed", 1, 100, 1);
    } else {
        b.trades({{"Seed", "First", 2, 1, 3, 99, 100}});
    }
}

void opposite_after_three_entries(bool buy, QtyType type) {
    Config c;
    c.initial_capital = 20000;
    c.pyramiding = 0;
    c.process_orders_on_close = true;
    c.margin_long = c.margin_short = 0;
    const bool cash = type == QtyType::CASH;
    Book b(c, [=](Book& s, int i) {
        if (i != 0) return;
        s.strategy_entry("budget", buy, missing, missing, cash ? 825 : 4.25,
                         "", "", 0, static_cast<int>(type));
        s.enter("five", buy, 5);
        s.enter("unit", !buy, 1);
    }, .25, 2, .25);
    b.set_syminfo_timezone("Etc/UTC");
    const Bar bars[] = {{80, 80, 80, 80, 1000, start}, {80, 80, 80, 80, 1000, start + minute}};
    b.run(bars, 2, "1", "1");
    b.completed(2);

    // Rules 4:251–254, 5:275 and 6:294 leave no place for five.
    // Rules 18:608–611,625–628 give Q. Buys fill first (3a:244, 13:463–468);
    // the two fills offset Q and leave one unit opposite the budget (16:579).
    const double q = cash ? 5 : 5.25;
    b.trades({{buy ? "budget" : "unit", buy ? "unit" : "budget", q, 0, 0, 80, 80}});
    b.position(1, buy ? -1 : 1, 1);
    b.remaining("unit", 0, 80, buy ? -1 : 1);
}

Config settings(int places = 1) {
    Config c;
    c.initial_capital = 10240;
    c.pyramiding = places;
    return c;
}

std::string signal(const Trade& t) {
    return t.entry_comment.empty() ? t.entry_id : t.entry_comment;
}

void funded_sell_stop() {
    Book b(settings(0), [](Book& s, int i) {
        if (i == 0) s.enter("held", true);
        if (i == 1) {
            s.strategy_entry("turn", false, missing, 60);
            s.strategy_exit("guard", "held", missing, 60);
        }
    });
    b.play({flat(64), flat(64), {64, 65, 59, 64, 1, 0}, flat(64)});
    b.held(1, 1);
    // Rules 4:251, 6:299, 13:463–466,479 and 16:552: turn sells two first;
    // guard keeps its collected unit and opens a second short.
    b.trades({{"held", "turn", 1, 1, 2, 64, 60}});
    check("net short after both stops", b.live_position_size(), -2);
    check("open lots", static_cast<int>(b.physical_position().lot_count), 2, "NOT COMPARED");
    b.open_lot(0, "turn", 2, 60, -1);
    b.open_lot(1, "guard", 2, 60, -1);
    check("report rows", b.report_trade_count(), 3, "NOT COMPARED");
    for (int i : {1, 2}) check("short is marked", b.get_report_trade(i).open_at_end, true);
}

void protective_stop(bool loss_text) {
    Book b(percent(1024, 150), [=](Book& s, int i) {
        if (i == 0) s.enter("held", true, 1);
        if (i != 1) return;
        if (loss_text) {
            s.strategy_exit_with_leg_comments("guard", "held", 68, 60, missing, missing,
                                              missing, 100, "bracket", missing, "",
                                              missing, missing, std::nullopt, "loss");
        } else {
            s.strategy_exit("guard", "held", 68, 60, missing, missing, missing, 100, "bracket");
        }
        s.strategy_entry("turn", false, missing, 60);
    });
    b.play({flat(64), flat(64), flat(64), {64, 65, 59, 64, 1, 0}, flat(64)});
    b.held(2, 1);
    // Rules 19:653–656 and 13:463–466,479 keep one sale after guard closes held.
    // Rule 15:547–550 selects the stop text; rules 16:552 and 25:847 mark turn.
    b.trades({{"held", "guard", 1, 1, 3, 64, 60, loss_text ? "loss" : "bracket"}});
    check("held entry signal", signal(b.get_trade(0)), "held");
    b.remaining("turn", 3, 60, -1);
    check("report rows", b.report_trade_count(), 2, "NOT COMPARED");
    const Trade mark = b.get_report_trade(1);
    check("turn is marked", mark.open_at_end, true);
    check("marked entry", mark.entry_id, "turn");
    check("mark bar", mark.exit_bar_index, 4);
    check("mark price", mark.exit_price, 64);
}

void two_entries_across_gap(bool up) {
    const char* name = up ? "short" : "held";
    const double gap = up ? 69 : 59;
    Book b(percent(10240, 10, 2), [=](Book& s, int i) {
        if (i == 0) s.enter(name, !up);
        if (i == 1) s.strategy_exit("guard", name, missing, up ? 72 : 56);
        if (i == 2) {
            s.enter(up ? "buy" : "sell", up);
            s.enter(name, !up);
            s.strategy_exit("guard", name, missing, up ? 68 : 60);
        }
    });
    b.play({flat(64), flat(64), flat(64), flat(gap), flat(gap)});
    b.held(2, up ? -16 : 16);
    // Rules 6:294–297, 10:400–414 and 11:424 restore guard for 16.
    // Rules 13:463–466,479, 15:545 and 16:552 put both buys before the sale
    // on the rise, but the returning buy before both sales on the fall.
    if (up) {
        b.trades({{"short", "buy", -16, 1, 3, 64, 69},
                  {"buy", "short", 16, 3, 3, 69, 69},
                  {"guard", "short", 16, 3, 3, 69, 69}});
        check("extra buy signal", signal(b.get_trade(2)), "guard");
        b.flat_end();
    } else {
        b.trades({{"held", "sell", 16, 1, 3, 64, 59},
                  {"held", "sell", 16, 3, 3, 59, 59},
                  {"held", "guard", 16, 3, 3, 59, 59}});
        for (int i : {0, 1, 2}) check("held entry signal", signal(b.get_trade(i)), "held");
        // Rules 3a:246, 18:604–611, 4:250–254, 6:294–301 and 10:400–414 give the old guard 16.
        // Rules 13:463–468,479, 16:552–561 and 25:847–850: the new guard sells 32
        // from flat at the gap open, leaving one short lot.
        check("final position", b.live_position_size(), -32);
        check("open lot count", static_cast<int>(b.physical_position().lot_count), 1);
    }
}

void short_at_end(const Book& b, double price) {
    b.remaining("turn", 2, price, -1);
    check("report rows", b.report_trade_count(), 2, "NOT COMPARED");
    check("original entry signal", signal(b.get_report_trade(0)), "held");
    const auto mark = b.get_report_trade(1);
    check("marked short", mark.open_at_end, true);
    check("marked entry", mark.entry_id, "turn");
    check("marked side is long", mark.is_long, false);
    check("marked quantity", mark.qty, 1);
    check("marked entry bar", mark.entry_bar_index, 2);
    check("marked entry price", mark.entry_price, price);
    check("short entry signal", signal(mark), "turn");
    check("mark bar", mark.exit_bar_index, 3);
    check("mark price", mark.exit_price, price);
}

void turn_across_stop() {
    Book b(settings(), [](Book& s, int i) {
        if (i == 0) s.enter("held", true, 1);
        if (i == 1) {
            s.enter("turn", false, 1);
            s.strategy_exit("guard", "held", 68, 60);
        }
    });
    b.play({flat(64), flat(64), flat(59), flat(59)});
    b.held(1, 1);
    // Rules 6:294–297, 10:413 and 16:579: the turn leaves no grant for guard.
    b.trades({{"held", "turn", 1, 1, 2, 64, 59}});
    short_at_end(b, 59);
}

void whole_close_after_turn() {
    Book b(settings(), [](Book& s, int i) {
        if (i == 0) s.enter("held", true);
        if (i == 1) {
            s.enter("turn", false);
            s.strategy_close_all();
        }
    });
    b.play(Bars(4, flat(64)));
    b.held(1, 1);
    // Rules 6:294–297, 7:310 and 16:579: the whole close finds no long in the book.
    b.trades({{"held", "turn", 1, 1, 2, 64, 64}});
    short_at_end(b, 64);
}

void print_closing_orders(const Book& b, const std::vector<pf_pending_order_v1_t>& resting) {
    for (const auto& order : resting) {
        std::fprintf(stderr, "closing order: id=%s side=%s kind=bracket units=%.17g "
                     "level=limit:%.17g,stop:%.17g fill bar=none exit id=none\n",
                     order.id, order.is_long ? "buy" : "sell", order.qty,
                     order.limit_price, order.stop_price);
    }
    for (const auto& event : b.native_events(0)) {
        if (!event.command) continue;
        const auto* fill = std::get_if<native_order::ExecutionAppliedEvent>(&*event.command);
        if (!fill || fill->interval_index() != 2) continue;
        const auto& order = fill->request();
        const auto* transaction = std::get_if<native_order::Transact>(&order.intent);
        const char* side = !transaction ? "unknown" : transaction->signed_units > 0 ? "buy" : "sell";
        const auto* stop = std::get_if<native_order::Stop>(&order.trigger);
        const auto* limit = std::get_if<native_order::Limit>(&order.trigger);
        const char* kind = stop ? "stop" : limit ? "limit" : "market";
        const double level = stop ? stop->price : limit ? limit->price : fill->resolved_price;
        std::string exits;
        for (std::size_t j = 0; j < fill->closed_trade_count; ++j) {
            if (j) exits += ',';
            exits += b.get_trade(static_cast<int>(fill->first_trade_index + j)).exit_id;
        }
        std::fprintf(stderr, "closing order: id=%s side=%s kind=%s units=%.17g level=%.17g "
                     "fill bar=%d exit id=%s fill price=%.17g closed=%.17g opened=%.17g\n",
                     order.label.c_str(), side, kind, fill->filled_working, level,
                     fill->interval_index(), exits.empty() ? "none" : exits.c_str(),
                     fill->resolved_price, fill->closed_units, fill->opened_units);
    }
}

void sale_on_closing_print() {
    auto c = settings();
    c.process_orders_on_close = true;
    std::vector<pf_pending_order_v1_t> resting;
    Book b(c, [&](Book& s, int i) {
        if (i == 0) s.enter("held", true);
        if (i == 2) {
            s.strategy_exit("guard", "held", 68, 65);
            // The sale puts the original bracket to sleep before the closing round.
            for (int j = 0; j < s.pending_order_count(); ++j) {
                pf_pending_order_v1_t order{};
                if (s.observe_pending_copy_v1(j, &order) == 0) resting.push_back(order);
            }
            s.enter("sell", false);
            s.enter("held", true);
        }
    });
    b.fixture_retain_all_events();
    b.play({flat(64), flat(64), {64, 69, 60, 64, 1, 0}, flat(64)});
    b.held(2, 1);
    bool sold = false;
    int guard_entries = 0;
    int guard_exits = 0;
    for (int i = 0; i < b.report_trade_count(); ++i) {
        const auto t = b.get_report_trade(i);
        if (t.entry_id == "guard") ++guard_entries;
        if (t.exit_id == "guard") ++guard_exits;
        // Rule 16:552 names the excess lot guard, so only that lot carries the guard signal.
        check("guard signal", signal(t) == "guard", t.entry_id == "guard");
        if ((t.entry_id == "sell" && t.entry_bar_index == 2)
            || (!t.open_at_end && t.exit_id == "sell" && t.exit_bar_index == 2))
            sold = true;
    }
    // Rule 16:552 gives the one unit left after the close a new lot named guard.
    if (guard_entries != 1) print_closing_orders(b, resting);
    check("guard entry", guard_entries, 1);
    // Rules 1:144–147, 3a:244, 9:358–363 and 10:390–398 give the returning buy its own guard.
    // At 64 the stop at 65 is reached and closes the last long unit (13:463–468, 16:552–561).
    check("guard exits", guard_exits, 1);
    check("sale on bar two", sold, true, "NOT COMPARED");
}

void bracket_on_new_short() {
    Book b(settings(0), [](Book& s, int i) {
        if (i == 0) s.enter("held", true, 4);
        if (i == 1) {
            s.enter("turn", false, 2);
            s.strategy_exit("half", "turn", 60, 68, missing, missing, missing, 50);
            s.strategy_exit("rest", "turn", missing, 68);
        }
    });
    b.play({flat(64), flat(64), {64, 65, 59, 64, 1, 0}, {64, 69, 63, 64, 1, 0}, flat(64)});
    b.held(1, 4);
    b.trades({{"held", "turn", 4, 1, 2, 64, 64},
              {"turn", "half", -1, 2, 2, 64, 60},
              {"turn", "rest", -1, 2, 3, 64, 68}});
    b.flat_end();
}

void reused_name_ends_guard() {
    auto c = settings();
    c.close_entries_rule_any = true;
    c.process_orders_on_close = true;
    Book b(c, [](Book& s, int i) {
        if (i == 0) s.enter("same", true);
        if (i == 1) s.strategy_exit("guard", "same", 64 * 1.05, 64 * .95);
        if (i == 2) s.enter("same", false);
        if (i == 5) s.strategy_close_all();
    }, .01);
    b.play(Bars(7, flat(64)));
    b.held(2, 1);
    b.trades({{"same", "same", 1, 0, 2, 64, 64},
              {"same", "Close position order", -1, 2, 5, 64, 64}});
    check("short closed by a bracket", b.get_trade(1).exit_from_bracket, false);
    b.flat_end();
}

void waiting_entry_keeps_bracket() {
    Book b(settings(2), [](Book& s, int i) {
        if (i == 0) s.enter("held", true);
        if (i == 1) {
            s.strategy_entry("waiting", true, missing, 128);
            s.bracket("attached", "waiting", 20);
        }
        if (i == 2) s.enter("turn", false);
        if (i == 3 || i == 6) s.strategy_close_all();
        if (i == 4) s.enter("waiting", true);
    }, .25);
    Bars bars(8, flat(64));
    bars[5] = {64, 69.25, 64, 64, 1, 0};
    b.play(bars);
    b.held(2, 1);
    b.held(3, -1);
    b.held(4, 0);
    b.trades({{"held", "turn", 1, 1, 3, 64, 64},
              {"turn", "Close position order", -1, 3, 4, 64, 64},
              {"waiting", "attached", 1, 5, 5, 64, 69}});
    check("short closed by a bracket", b.get_trade(1).exit_from_bracket, false);
    b.flat_end();
}

void two_lots_with_stops() {
    Book b(percent(704, 10, 2), [](Book& s, int i) {
        if (i == 0 || i == 2) s.enter("add", true);
        s.bracket("guard", "add", 8);
    });
    b.play({flat(64), flat(64), flat(68), flat(68), {68, 69, 55, 68, 1, 0}, flat(68)});
    b.held(1, 1);
    b.held(3, 2);
    b.trades({{"add", "guard", 1, 1, 4, 64, 60}, {"add", "guard", 1, 3, 4, 68, 56}});
    b.flat_end();
}

void play_chart(Book& b, std::initializer_list<Bar> chart, int signal_bar, double held,
                bool magnify = false, bool daily = false) {
    const auto period = (daily ? 1440 : 15) * minute;
    auto time = 4 * period;
    Bars feed;
    for (Bar bar : chart) {
        if (magnify) {
            feed.push_back({bar.open, bar.open, bar.open, bar.open, 1, time});
            bar.timestamp = time + period / 3;
            feed.push_back(bar);
            feed.push_back({bar.close, bar.close, bar.close, bar.close, 1, time + 2 * period / 3});
        } else {
            bar.timestamp = time;
            bar.volume = 3;
            feed.push_back(bar);
        }
        time += period;
    }
    const char* interval = daily ? "D" : "15";
    b.run(feed.data(), static_cast<int>(feed.size()), magnify ? (daily ? "480" : "5") : interval,
          interval, magnify);
    b.completed(static_cast<int>(chart.size()));
    ReportC report{};
    b.fill_report(&report);
    const auto smaller = report.magnifier_sub_bars_total;
    BacktestEngine::free_report(&report);
    check("smaller bars", smaller, magnify ? 3 * static_cast<int>(chart.size()) : 0, "NOT COMPARED");
    b.held(signal_bar, held);
}

void stop_above_budget() {
    Book b(fixed(656, .25), [](Book& s, int i) {
        if (i == 0) s.enter("held", false, 8);
        if (i == 1) s.strategy_entry("turn", true, missing, 54, 12);
        if (i == 2) s.strategy_cancel("turn");
    });
    play_chart(b, {flat(48), {48, 50, 48, 50, 1, 0}, {50, 55, 50, 54, 1, 0}}, 1, -8);
    b.trades({});
    b.remaining("held", 1, 48, -8);
}

void funded_stop_turn() {
    Book b(fixed(4710.75, .25), [](Book& s, int i) {
        if (i == 0) s.enter("held", false, 75);
        if (i == 1) s.strategy_entry("turn", true, missing, 52, 90);
    });
    play_chart(b, {flat(48), flat(48), {48, 54, 48, 54, 1, 0}}, 1, -75);
    // Rule 21:699–709,716,728,767–768 sizes and names the first call at the high.
    b.trades({{"held", "turn", -75, 1, 2, 48, 52},
              {"turn", "Close position order", 24, 2, 2, 52, 54, "Margin call"}});
    b.remaining("turn", 2, 52, 66);
}

void cheaper_open_after_cut() {
    Book b(fixed(1460), [](Book& s, int i) {
        if (i == 0) s.enter("held", false, 3);
        if (i == 1) s.enter("turn", true, 18);
    }, 1, 2);
    play_chart(b, {flat(45), flat(45), flat(37)}, 1, -3);
    b.trades({{"held", "turn", -3, 1, 2, 45, 37}});
    b.flat_end();
}

void funded_market_turn() {
    Book b(fixed(1010, .25), [](Book& s, int i) {
        if (i == 0) s.enter("held", false, 8);
        if (i == 1) s.enter("turn", true, 20);
    });
    play_chart(b, {flat(48), flat(48), flat(50)}, 1, -8);
    // Rule 21:704–709,728,767–768 takes one unit at the open under the first call.
    b.trades({{"held", "turn", -8, 1, 2, 48, 50},
              {"turn", "Close position order", 1, 2, 2, 50, 50, "Margin call"}});
    b.remaining("turn", 2, 50, 19);
}

void gap_above_budget(bool closes) {
    Book b(equity(579), [=](Book& s, int i) {
        if (i == 0) s.enter("held", true);
        if (i == 1) {
            s.enter("turn", false);
            if (closes) {
                s.strategy_close("held");
                s.strategy_close_all();
            }
        }
        if (closes && i == 3) s.enter("later", false);
    });
    if (closes) {
        play_chart(b, {flat(48), flat(48), flat(54), flat(48), flat(48)}, 1, 12);
        b.trades({{"held", "later", 12, 1, 4, 48, 48}});
        b.remaining("later", 4, 48, -12);
    } else {
        play_chart(b, {flat(48), flat(48), flat(49)}, 1, 12);
        b.trades({});
        b.remaining("held", 1, 48, 12);
    }
}

void gap_keeps_short() {
    Book b(equity(756), [](Book& s, int i) {
        if (i == 0) s.enter("held", false, 3);
        if (i == 2) s.enter("turn", true);
    });
    play_chart(b, {flat(52), flat(52), flat(48), flat(50)}, 2, -3);
    b.trades({});
    b.remaining("held", 1, 52, -3);
}

void small_deficit_after_turn() {
    constexpr double tick = 1.0 / 1024;
    constexpr double next = 64 + tick;
    Book b(equity(16 * (2 * next - 64) - tick), [](Book& s, int i) {
        if (i == 0) s.enter("held", false);
        if (i == 1) s.enter("turn", true);
    }, tick);
    play_chart(b, {flat(64), flat(64), flat(next)}, 1, -16);
    // Rule 21:704–709,728,767–768 gives the first call one unit for a one tick deficit.
    b.trades({{"held", "turn", -16, 1, 2, 64, next},
              {"turn", "Close position order", 1, 2, 2, next, next, "Margin call"}});
    b.remaining("turn", 2, next, 15);
}

void repeated_buy_stop() {
    Book b(fixed(635, .5), [](Book& s, int i) {
        if (i <= 1) s.strategy_entry("buy", true, missing, 38, 17);
    });
    const Bar reach{34, 39, 34, 34, 1, 0};
    play_chart(b, {flat(34), reach, reach}, 0, 0);
    b.trades({});
    b.flat_end();
}

void slipped_buy() {
    constexpr double tick = 1e-9;
    auto c = fixed((32 + 2 * tick) * 8);
    c.slippage = 1;
    Book b(c, [](Book& s, int i) {
        if (i == 0) s.enter("buy", true, 8);
    }, tick);
    play_chart(b, {flat(32 - 2 * tick), flat(32)}, 0, 0);
    b.trades({});
    b.flat_end();
}

void fee_per_order() {
    auto c = fixed(935, 16);
    c.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
    Book b(c, [](Book& s, int i) {
        if (i == 0) s.enter("held", false, 8);
        if (i == 1) s.enter("turn", true, 24);
    });
    play_chart(b, {flat(38), flat(38), flat(38)}, 1, -8);
    // Rules 17:589–591 and 21:699–709,728,767–768 count both fees at the pause.
    // The shortfall of 9 calls for one of the 24 new units at 38.
    b.trades({{"held", "turn", -8, 1, 2, 38, 38},
              {"turn", "Close position order", 1, 2, 2, 38, 38, "Margin call"}});
    b.remaining("turn", 2, 38, 23);
}

void whole_units_missing() {
    Book b(fixed(1268, 4), [](Book& s, int i) {
        if (i == 0) s.strategy_entry("buy", true, missing, 42, 30);
    });
    play_chart(b, {flat(39), {39, 44, 39, 44, 1, 0}}, 0, 0);
    // Rules 2:219 and 21:699–709,728,767–768: sell 4 × floor(112/44) at the high.
    b.trades({{"buy", "Close position order", 8, 1, 1, 42, 44, "Margin call"}});
    b.remaining("buy", 1, 42, 22);
}

void fraction_missing() {
    Book b(fixed(651, 1), [](Book& s, int i) {
        if (i == 0) s.strategy_entry("buy", true, missing, 36, 18);
    });
    play_chart(b, {flat(33), {33, 41, 33, 37, 1, 0}}, 0, 0);
    // Rules 2:219 and 21:699–709,728,767–768: the next pause at 41 finds 15 missing.
    b.trades({{"buy", "Close position order", 1, 1, 1, 36, 41, "Margin call"}});
    b.remaining("buy", 1, 36, 17);
}

void close_first_then_turn(bool magnify) {
    auto c = fixed(4000);
    c.pyramiding = 3;
    Book b(c, [](Book& s, int i) {
        if (i == 0) s.enter("first", true);
        if (i == 1) s.enter("second", true);
        if (i == 3) {
            s.strategy_close("first");
            s.enter("turn", false);
        }
    });
    play_chart(b, {flat(46), flat(47), flat(48), flat(49), flat(50)}, 3, 2, magnify);
    b.trades({{"first", "Close entry(s) order first", 1, 1, 4, 47, 50},
              {"second", "turn", 1, 2, 4, 48, 50}});
    b.remaining("turn", 4, 50, -1);
}

void close_new_short() {
    Book b(fixed(2500), [](Book& s, int i) {
        if (i == 0) s.enter("first", true, 2);
        if (i == 1) s.enter("held", false, 17);
        if (i == 2) s.strategy_close("held");
    });
    play_chart(b, {flat(43), flat(43), flat(44), flat(45)}, 2, -17);
    b.trades({{"first", "held", 2, 1, 2, 43, 44},
              {"held", "Close entry(s) order held", -17, 2, 3, 44, 45}});
    b.flat_end();
}

void both_prices_at_one_print() {
    Book b(fixed(1800), [](Book& s, int i) {
        if (i == 0) {
            s.strategy_entry("limit", false, 40, missing, 1);
            s.strategy_entry("stop", true, missing, 40, 1);
        }
    });
    play_chart(b, {flat(37), {37, 41, 37, 40, 1, 0}}, 0, 0, true, true);
    // Rules 6:299, 13:463–470 and 25:841: stop buys before limit sells at the same print.
    b.trades({{"stop", "limit", 1, 1, 1, 40, 40}});
    b.flat_end();
}

void empty_name(bool buy) {
    int queued = -1;
    Book b(Config{}, [&](Book& s, int i) {
        // Only the close can take an empty target. Reuse the held entry's name.
        if (i == 0) s.enter("held", buy);
        if (i == 1) {
            s.enter("Opposite", !buy);
            s.enter("held", buy);
            s.strategy_close("Opposite");
            s.strategy_close("");
            queued = s.pending_order_count();
            std::fprintf(stderr, "COMPARED %s: orders at the second close=%d\n",
                         buy ? "empty long name" : "empty short name", queued);
        }
    }, 0, 1, 0);
    Bars bars;
    for (int i = 1; i <= 4; ++i)
        bars.push_back({100, 101, 99, 100, 1000, i * 10 * minute});
    b.run(bars.data(), 4);
    check("orders at the second close", queued, 3, "NOT COMPARED");
}

void residual_short(bool close_it) {
    Book b(percent(1000000, 10), [=](Book& s, int i) {
        if (i == 0) s.enter("Short", false);
        if (i == 1) {
            s.enter("Long", true);
            s.enter("Short", false);
            s.strategy_close("Long");
            s.strategy_close("Short");
        }
        if (i == 2 && close_it) s.strategy_close("Short");
    }, 0, 1, 0);
    Bars bars{{100, 100, 100, 100, 1000, 600000},
              {100, 100.5, 89.5, 90, 1000, 1200000},
              {90, 90.5, 89.5, 90, 1000, 1800000},
              {90, 90.5, 89.5, 90, 1000, 2400000}};
    if (close_it) bars.push_back({90, 90, 90, 90, 1000, 3000000});
    b.run(bars.data(), static_cast<int>(bars.size()));
    b.completed(static_cast<int>(bars.size()));
    if (close_it) {
        check("live lots before covering", b.seen[2].lots, 1);
        return;
    }

    // The only other buy is the named close. Rule 16 gives its excess a new lot.
    check("closed count", b.trade_count(), 3, "NOT COMPARED");
    check("original entry", b.get_trade(0).entry_id, "Short");
    check("first buy", b.get_trade(1).entry_id, "Long");
    int from_close = 0;
    for (int i = 0; i < b.trade_count(); ++i) {
        const Trade t = b.get_trade(i);
        if (t.is_long && t.entry_id != "Long" && t.entry_id != "Short"
            && !t.entry_id.empty() && t.exit_id == "Short" && t.qty == 1000
            && t.entry_bar_index == 2 && t.exit_bar_index == 2)
            ++from_close;
    }
    check("lots opened by the close", from_close, 1);
    check("report rows", b.report_trade_count(), 4, "NOT COMPARED");
    const Trade mark = b.get_report_trade(3);
    check("remaining lot is marked", mark.open_at_end, true);
    check("remaining entry", mark.entry_id, "Short");
    check("remaining lot is short", mark.is_long, false);
}
} // namespace

int main() {
    int failures = 0;
    const auto test = [&](const std::string& name, auto run) {
        try {
            run();
        } catch (const std::exception& e) {
            std::cerr << name << ": " << e.what() << '\n';
            ++failures;
        }
    };
    for (bool reuse : {false, true}) {
        const std::string names = reuse ? " with a reused name" : " with distinct names";
        test("quarter of the short" + names, [=] { separate_turns(reuse, true); });
        test("quarter of the long" + names, [=] { separate_turns(reuse, false); });
        test("long batch" + names, [=] { batched_turns(true, reuse); });
        test("short batch" + names, [=] { batched_turns(false, reuse); });
    }
    test("replacing a sale", [] { replacing_a_sale(false); });
    test("replacing a restricted sale", [] { replacing_a_sale(true); });
    for (bool buy : {true, false}) {
        const std::string side = buy ? "buy" : "sell";
        test("three entries starting with a cash " + side,
             [=] { opposite_after_three_entries(buy, QtyType::CASH); });
        test("three entries starting with an equity " + side,
             [=] { opposite_after_three_entries(buy, QtyType::PERCENT_OF_EQUITY); });
    }
    test("funded sell stop", funded_sell_stop);
    test("stop with loss text", [] { protective_stop(true); });
    test("stop with common text", [] { protective_stop(false); });
    test("two entries across a rise", [] { two_entries_across_gap(true); });
    test("two entries across a fall", [] { two_entries_across_gap(false); });
    test("turn across a stop", turn_across_stop);
    test("whole close after a turn", whole_close_after_turn);
    test("sale on the closing print", sale_on_closing_print);
    test("bracket on the new short", bracket_on_new_short);
    test("reused name ends the guard", reused_name_ends_guard);
    test("waiting entry keeps its bracket", waiting_entry_keeps_bracket);
    test("two lots with stops", two_lots_with_stops);
    test("stop above budget", stop_above_budget);
    test("funded stop turn", funded_stop_turn);
    test("cheaper open after a cut", cheaper_open_after_cut);
    test("funded market turn", funded_market_turn);
    test("gap above budget", [] { gap_above_budget(false); });
    test("gap with both closes", [] { gap_above_budget(true); });
    test("gap keeps the short", gap_keeps_short);
    test("small deficit after a turn", small_deficit_after_turn);
    test("repeated buy stop", repeated_buy_stop);
    test("slipped buy", slipped_buy);
    test("fee per order", fee_per_order);
    test("whole units missing", whole_units_missing);
    test("fraction missing", fraction_missing);
    test("close first then turn", [] { close_first_then_turn(false); });
    test("close first then turn with smaller bars", [] { close_first_then_turn(true); });
    test("close the new short", close_new_short);
    test("both prices at one print", both_prices_at_one_print);
    test("empty long name", [] { empty_name(true); });
    test("empty short name", [] { empty_name(false); });
    test("cover the residual short", [] { residual_short(true); });
    test("mark the residual short", [] { residual_short(false); });
    return failures == 0 ? 0 : 1;
}
