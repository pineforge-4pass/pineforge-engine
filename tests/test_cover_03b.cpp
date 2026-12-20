#include <pineforge/order_action.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
class Host : public source::PineStrategyHost {
public:
    using source::PineStrategyHost::closed_trade_exit_id;
};

// Rule 7, docs/order-machine.md:90–99: reports use the target, not the call site.
constexpr const char* close_all_name = "Close position order";
std::string named_exit(const char* entry) {
    return std::string("Close entry(s) order ") + entry;
}

using Config = source::PineStrategyConfig;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t quarter = 900'000;
constexpr std::int64_t time_at(int bar) {
    return 1'704'067'200'000LL + quarter * bar;
}

struct Check {
    std::string name;
    bool ok = true;

    template<class A, class B>
    bool expect(const std::string& field, const A& actual, const B& expected,
                bool prerequisite = false) {
        if (actual == expected) return true;
        std::cerr << (prerequisite ? "NOT COMPARED " : "FAIL ") << name << ": "
                  << field << " expected " << expected << ", got " << actual << '\n';
        ok = false;
        return false;
    }

    bool completed(const Host& host) {
        return expect("run status", host.last_run_status(), 0, true)
            && expect("run error", host.last_error(), std::string{}, true);
    }

    bool count(const Host& host, std::size_t wanted) {
        if (!expect("trade rows", host.closed_trade_count(), wanted, true)) return false;
        for (std::size_t i = 0; i < wanted; ++i) {
            if (!expect("trade " + std::to_string(i) + " open at end",
                        host.get_trade(static_cast<int>(i)).open_at_end, false, true)) return false;
        }
        return true;
    }

    void near(const std::string& field, double actual, double wanted) {
        if (!(std::abs(actual - wanted) <= 1e-9)) expect(field, actual, wanted);
    }

    void trade(const Host& host, int i, const char* entry, const std::string& exit,
               bool buy, double units, int from, double in,
               int to, double out, bool times = false) {
        const auto row = host.get_trade(i);
        const auto field = "trade " + std::to_string(i) + " ";
        expect(field + "entry", row.entry_id, entry);
        expect(field + "displayed exit", host.closed_trade_exit_id(i), exit);
        expect(field + "side", row.is_long, buy);
        expect(field + "units", row.qty, units);
        expect(field + "entry bar", row.entry_bar_index, from);
        expect(field + "exit bar", row.exit_bar_index, to);
        near(field + "entry price", row.entry_price, in);
        near(field + "exit price", row.exit_price, out);
        if (times) {
            expect(field + "entry time", row.entry_time, time_at(from));
            expect(field + "exit time", row.exit_time, time_at(to));
        }
    }
};

void regular_market(Host& host) {
    host.set_syminfo_session("24x7");
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_mintick(.01);
}

struct Batch {
    const char* name;
    bool buy;
    const char* first;
    const char* second;
    double seed, fixed, other;
    int slots;
    bool withdraw;
};

class BatchHost final : public Host {
public:
    explicit BatchHost(Batch row) : b(row) {
        Config c;
        c.initial_capital = 100'000;
        c.pyramiding = b.slots;
        c.default_qty_value = b.fixed;
        configure_pine_strategy(c);
        regular_market(*this);
        set_syminfo_metadata("qty_step", .001);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar& bar) override {
        ++calls;
        switch (pine_bar_index()) {
        case 0:
            strategy_entry("base", b.buy, missing, missing, b.seed);
            break;
        case 2:
            before = native_open_lots(bar.close);
            strategy_close("base", "c1", missing, missing, false, 1);
            strategy_entry(b.first, !b.buy);
            if (b.slots == 1) strategy_close("base", "c2", missing, missing, false, 2);
            if (b.withdraw) strategy_cancel(b.first);
            strategy_entry(b.second, !b.buy, missing, missing, b.other);
            break;
        case 3:
            after = native_open_lots(bar.close);
            waiting = pending_order_count();
            if (b.slots == 2) strategy_close_all();
            else {
                strategy_close(b.first, "", missing, missing, false, 3);
                strategy_close(b.second, "", missing, missing, false, 4);
            }
            break;
        case 4:
            if (b.slots == 1) strategy_close_all();
            break;
        }
    }

    Batch b;
    std::vector<NativeOpenLot> before, after;
    int calls = 0, waiting = -1;
};

bool named_close(Batch b) {
    Check check{b.name};
    BatchHost h(b);
    std::array<Bar, 8> bars{};
    for (int i = 0; i < 8; ++i) {
        const double p = 100 + i;
        bars[i] = {p, p + 2, p - 1, p + 1, 1000, time_at(i)};
    }
    h.run(bars.data(), 8, "15", "15", false);
    const double sign = b.buy ? 1 : -1;
    const double seed = std::isnan(b.seed) ? b.fixed : b.seed;
    if (!check.completed(h) || !check.expect("calculations", h.calls, 8, true)
        || !check.expect("seed lots", h.before.size(), 1U, true)
        || !check.expect("seed name", h.before[0].entry_label, "base", true)
        || !check.expect("seed units", h.before[0].signed_units, sign * seed, true))
        return false;

    const bool two = b.slots == 2;
    const char* first = b.withdraw ? b.second : b.first;
    // Rules 4, 6, 8, docs/order-machine.md:250–254,301,345–351.
    // Withdrawal restores the three held units. The sale is 4.5 + 3 = 7.5.
    const double units = b.withdraw ? 7.5 : b.fixed;
    check.expect("pending after entries", h.waiting, 0);
    if (!check.expect("lots after entries", h.after.size(), two ? 2U : 1U, true))
        return false;
    check.expect("first lot", h.after[0].entry_label, first);
    check.expect("first units", h.after[0].signed_units, -sign * units);
    if (two) {
        check.expect("second lot", h.after[1].entry_label, b.second);
        check.expect("second units", h.after[1].signed_units, -sign * b.other);
    }

    std::vector<native_order::ExecutionAppliedEvent> fills;
    int second_fills = 0;
    for (const auto& event : h.native_events(0)) {
        if (!event.command) continue;
        if (const auto* f = std::get_if<native_order::ExecutionAppliedEvent>(&*event.command)) {
            fills.push_back(*f);
            if (f->request().label == b.second) ++second_fills;
        }
    }
    check.expect("second entry fills", second_fills, two || b.withdraw ? 1 : 0);
    if (!check.expect("applied fills", fills.size(), two ? 5U : 4U, true)) return false;
    const auto fill = [&](int i, const char* id, int bar, double opened, double closed) {
        const auto& f = fills[i];
        const auto prefix = "fill " + std::to_string(i) + " ";
        if (id) check.expect(prefix + "name", f.request().label, id);
        check.expect(prefix + "time", f.interval_open_ms(), time_at(bar));
        check.expect(prefix + "opened", f.opened_units, opened);
        check.expect(prefix + "closed", f.closed_units, closed);
    };
    fill(0, "base", 1, sign * seed, 0);
    fill(1, nullptr, 3, 0, seed);
    check.expect("close comment", fills[1].request().comment, "c1");
    fill(2, first, 3, -sign * units, 0);
    if (two) fill(3, b.second, 3, -sign * b.other, 0);
    fill(two ? 4 : 3, nullptr, 4, 0, two ? units + b.other : units);
    if (!check.count(h, two ? 3 : 2)) return false;
    check.trade(h, 0, "base", named_exit("base"), b.buy, seed, 1, 101, 3, 103, true);
    check.trade(h, 1, first, two ? close_all_name : named_exit(first), !b.buy, units, 3, 103, 4, 104, true);
    if (two) check.trade(h, 2, b.second, close_all_name, !b.buy, b.other, 3, 103, 4, 104, true);
    check.expect("final position", h.physical_position().signed_units, 0.0);
    check.expect("working requests", h.native_working_requests().size(), 0U);
    return check.ok;
}

class TurnHost final : public Host {
public:
    TurnHost(bool buy, bool repeat, double distance)
        : held_long(buy), twice(repeat), offset(distance), turn(buy ? "S" : "L") {
        Config c;
        c.pyramiding = 2;
        configure_pine_strategy(c);
        regular_market(*this);
    }

    void on_source_bar(const Bar& bar) override {
        ++calls;
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("A", held_long);
        if (i == 1) strategy_entry("B", held_long);
        if (i == 2) {
            held = native_open_lots(bar.close);
            strategy_close("A");
            strategy_entry(turn, !held_long);
            if (twice) strategy_entry(turn, !held_long);
            if (offset > 0) {
                const double change = held_long ? offset : -offset;
                strategy_exit("LIM", turn, bar.close - change, missing, missing, missing,
                              missing, 100, {}, .5);
                strategy_exit("STP", turn, missing, bar.close + change, missing, missing,
                              missing, 100, {}, .5);
            }
        }
        if (i >= 3 && i <= 6) position[i - 3] = live_position_size();
        if (i == (offset > 0 ? 5 : 3)) strategy_close_all();
    }

    bool ready(Check& check, int count) const {
        const double sign = held_long ? 1 : -1;
        return check.completed(*this) && check.expect("calculations", calls, count, true)
            && check.expect("held lots", held.size(), 2U, true)
            && check.expect("older lot", held[0].entry_label, "A", true)
            && check.expect("older units", held[0].signed_units, sign, true)
            && check.expect("younger lot", held[1].entry_label, "B", true)
            && check.expect("younger units", held[1].signed_units, sign, true);
    }

    const bool held_long, twice;
    const double offset;
    const char* turn;
    int calls = 0;
    std::vector<NativeOpenLot> held;
    std::array<double, 4> position{missing, missing, missing, missing};
};

bool repeated_turn(bool buy, bool twice) {
    Check check{std::string(buy ? "long" : "short") + (twice ? " repeated turn" : " single turn")};
    TurnHost h(buy, twice, 0);
    std::array<Bar, 5> bars{};
    for (int i = 0; i < 5; ++i) {
        const double p = 100 + i;
        bars[i] = {p, p + 1, p - 1, p, 1000, time_at(i)};
    }
    h.run(bars.data(), 5, "15", "15", false);
    if (!h.ready(check, 5)) return false;
    // Rule 5: the second call corrects the first to a single unit.
    check.expect("after turn", h.position[0], twice ? 0.0 : buy ? -1.0 : 1.0);
    check.expect("after cleanup", h.live_position_size(), 0.0);
    if (!check.count(h, twice ? 2 : 3)) return false;
    check.trade(h, 0, "A", named_exit("A"), buy, 1, 1, 101, 3, 103);
    check.trade(h, 1, "B", h.turn, buy, 1, 2, 102, 3, 103);
    if (!twice) check.trade(h, 2, h.turn, close_all_name, !buy, 1, 3, 103, 4, 104);
    return check.ok;
}

struct HalfExit {
    const char* name;
    int bar;
    double price;
};

struct Bracket {
    const char* name;
    bool buy;
    double offset;
    double high3, low3, high4, low4;
    HalfExit first, second;
    double at3, at4, at5;
};

bool half_exits(const Bracket& b) {
    Check check{b.name};
    TurnHost h(b.buy, false, b.offset);
    std::array<Bar, 7> bars{};
    for (int i = 0; i < 7; ++i) {
        const double high = i >= 5 ? 100 + b.offset - .02 : 101;
        const double low = i >= 5 ? 100 - b.offset + .02 : 99;
        bars[i] = {100, high, low, 100, 1000, time_at(i)};
    }
    bars[3].high = b.high3;
    bars[3].low = b.low3;
    bars[4].high = b.high4;
    bars[4].low = b.low4;
    h.run(bars.data(), 7, "15", "15", false);
    if (!h.ready(check, 7) || !check.count(h, 4)) return false;
    check.trade(h, 0, "A", named_exit("A"), b.buy, 1, 1, 100, 3, 100, true);
    check.trade(h, 1, "B", h.turn, b.buy, 1, 2, 100, 3, 100, true);
    check.trade(h, 2, h.turn, b.first.name, !b.buy, .5, 3, 100, b.first.bar, b.first.price, true);
    check.trade(h, 3, h.turn, b.second.name, !b.buy, .5, 3, 100, b.second.bar, b.second.price, true);
    check.expect("bar 3", h.position[0], b.at3);
    check.expect("bar 4", h.position[1], b.at4);
    check.expect("bar 5", h.position[2], b.at5);
    check.expect("bar 6", h.position[3], 0.0);
    check.expect("final position", h.live_position_size(), 0.0);
    check.expect("working requests", h.native_working_requests().size(), 0U);
    return check.ok;
}

class Replay final : public Host {
public:
    std::function<void(int, const Bar&)> calls;
    int last = -1;
    void on_source_bar(const Bar& bar) override {
        last = pine_bar_index();
        calls(last, bar);
    }
    double visible() const { return signed_position_size(); }

    bool run_regular(Check& check, bool higher = false) {
        const Bar bars[] = {
            {99, 101, 98, 100, 1000, time_at(0)},
            {101, 103, 100, 101, 1000, time_at(1)},
            {102, 104, 101, 102, 1000, time_at(2)},
            {103, 107, 102, 104, 1000, time_at(3)},
            {104, higher ? 111.0 : 106.0, 103, 104, 1000, time_at(4)},
            {105, 107, 104, 105, 1000, time_at(5)},
            {106, 108, 105, 106, 1000, time_at(6)},
        };
        run(bars, 7, "15", "15", false);
        return check.completed(*this) && check.expect("last calculation", last, 6, true);
    }
};

enum class Change { overlap, on_fill, add, reverse, close, reopen, all_gate, named_gate };

bool reentry(Change path, const char* name) {
    Check check{name};
    Replay h;
    Config c;
    const bool gate = path == Change::all_gate || path == Change::named_gate;
    c.initial_capital = 100'000;
    c.pyramiding = path == Change::add || path == Change::reopen ? 2 : 1;
    c.process_orders_on_close = gate || path == Change::overlap
        || path == Change::close || path == Change::reopen;
    c.calc_on_order_fills = path == Change::on_fill;
    c.close_entries_rule_any = path == Change::named_gate;
    h.configure_pine_strategy(c);
    regular_market(h);
    h.set_syminfo_pointvalue(1);
    if (path == Change::overlap) h.set_syminfo_metadata("qty_step", .5);

    double before = missing, after = missing, final = missing, at_gate = missing, added = missing;
    int seeds = 0, evaluations = 0;
    h.calls = [&](int i, const Bar& bar) {
        if (i == 0) {
            if (gate && h.visible() != 0) return;
            ++seeds;
            if (gate || path == Change::reopen) h.strategy_entry("L", true);
            else h.strategy_entry("L", true, missing, missing, 1);
        }
        if (i == 1 && gate) {
            before = h.live_position_size();
            if (path == Change::named_gate) h.strategy_close("L");
            else h.strategy_close_all();
            at_gate = h.visible();
            if (at_gate == 0) {
                ++seeds;
                h.strategy_entry("L", true);
            }
        }
        if (i == 1 && path == Change::add) h.strategy_order("A", true, 1);
        if (i == 2 && path == Change::add) {
            added = h.live_position_size();
            h.strategy_close("L", "", 1);
        }
        if (!gate && i == (path == Change::add ? 3 : 2)) {
            before = h.live_position_size();
            if (path == Change::reopen) {
                if (h.visible() > 0) {
                    h.strategy_close("L");
                    h.strategy_entry("L_add", true);
                }
            } else if (path == Change::reverse) {
                h.strategy_entry("S", false, missing, missing, 1);
            } else {
                h.strategy_close_all();
                if ((path == Change::overlap || path == Change::add) && bar.close >= 102)
                    h.strategy_entry("S", false, missing, missing, 1);
            }
        }
        if (i == 3 && path == Change::on_fill && ++evaluations == 1
            && bar.close >= 102 && h.visible() == 0)
            h.strategy_entry("S", false, 106, missing, 1);
        if (i == 5 && std::isnan(after)) {
            after = h.live_position_size();
            if (!gate && path != Change::close) h.strategy_close_all();
        }
        if (i == 6) final = h.live_position_size();
    };
    if (!h.run_regular(check) || !check.expect("before close", before, 1.0, true)) return false;
    check.expect("last position", final, 0.0);
    if (gate) {
        check.expect("gate position", at_gate, 1.0);
        check.expect("seed calls", seeds, 1);
    }
    if (path == Change::add && !check.expect("after addition", added, 2.0, true)) return false;
    if (path == Change::on_fill && evaluations < 2) {
        std::cerr << "NOT COMPARED " << name << ": expected at least 2 calculations on bar 3, got "
                  << evaluations << '\n';
        return false;
    }
    const bool single = gate || path == Change::close;
    check.expect("before cleanup", after, single ? 0.0 : path == Change::reopen ? 1.0 : -1.0);
    if (!check.count(h, single ? 1 : path == Change::add ? 3 : 2)) return false;
    if (gate) {
        const auto exit = path == Change::named_gate ? named_exit("L") : close_all_name;
        check.trade(h, 0, "L", exit, true, 1, 0, 100, 1, 101);
    } else if (c.process_orders_on_close) {
        const auto exit = path == Change::reopen ? named_exit("L") : close_all_name;
        check.trade(h, 0, "L", exit, true, 1, 0, 100, 2, 102);
        if (path == Change::reopen) check.trade(h, 1, "L_add", close_all_name, true, 1, 2, 102, 5, 105);
        if (path == Change::overlap) check.trade(h, 1, "S", close_all_name, false, 1, 2, 102, 5, 105);
    } else {
        const auto exit = path == Change::add ? named_exit("L")
            : path == Change::reverse ? "S" : close_all_name;
        check.trade(h, 0, "L", exit, true, 1, 1, 101, 3, 103);
        if (path == Change::add) {
            check.trade(h, 1, "A", close_all_name, true, 1, 2, 102, 4, 104);
            check.trade(h, 2, "S", close_all_name, false, 1, 4, 104, 6, 106);
        } else {
            check.trade(h, 1, "S", close_all_name, false, 1, 3, path == Change::on_fill ? 106 : 103, 6, 106);
        }
    }
    return check.ok;
}

enum class Offers { cancel_all, close_all, withdraw, single, later, guarded };

bool offers(Offers path, const char* name) {
    Check check{name};
    Replay h;
    const bool guarded = path == Offers::guarded;
    const bool seeded = guarded || path == Offers::close_all;
    const bool later = path == Offers::later;
    Config c;
    c.initial_capital = 100'000;
    c.pyramiding = path == Offers::single ? 1 : 2;
    h.configure_pine_strategy(c);
    regular_market(h);
    h.set_syminfo_pointvalue(1);
    double before = missing, after = missing, final = missing;
    int pending = -1, remaining = -1, after_crossing = -1;
    const auto offer = [&](const char* id, double price) {
        h.strategy_entry(id, false, price, missing, 1, {}, "Turn", 1);
    };
    h.calls = [&](int i, const Bar& bar) {
        if (i == 0 && seeded) h.strategy_entry("L", true, missing, missing, 1);
        if (i == 1 && guarded)
            h.strategy_exit("Guard", "L", 105, missing, missing, missing, missing,
                            100, {}, missing, {}, missing, 600);
        if (i == 2) {
            before = h.live_position_size();
            if (guarded || path == Offers::cancel_all) h.strategy_cancel_all();
            if (seeded) h.strategy_close_all();
            if (guarded) {
                if (bar.close >= 102) {
                    offer("S", 104);
                    offer("Peer", 105);
                    offer("Withdrawn", 103.5);
                    h.strategy_cancel("Withdrawn");
                }
            } else if (path == Offers::single) {
                h.strategy_entry("Near", false, 103.5, missing, 1);
            } else {
                offer("Near", later ? 108 : 103.5);
                offer("Middle", later ? 109 : 104);
                offer("Far", later ? 110 : 105);
                if (path == Offers::withdraw) h.strategy_cancel("Near");
            }
        }
        if (i == 3 && later) {
            pending = h.pending_order_count();
            h.strategy_cancel("Near");
            remaining = h.pending_order_count();
        }
        if (i == 5) {
            after = h.live_position_size();
            if (later) after_crossing = h.pending_order_count();
            if (guarded || after < 0) h.strategy_close_all();
        }
        if (i == 6) final = h.live_position_size();
    };
    if (!h.run_regular(check, later)
        || !check.expect("before offers", before, seeded ? 1.0 : 0.0, true)) return false;
    check.expect("last position", final, 0.0);
    if (guarded) return check.ok;
    // Rule 8, docs/order-machine.md:345–351: removing Near takes both peers.
    if (later) {
        check.expect("before withdrawal", pending, 3);
        check.expect("immediately after withdrawal", remaining, 0);
        check.expect("after crossing all three prices", after_crossing, 0);
    }
    if (later || path == Offers::withdraw) {
        check.expect("after withdrawal", after, 0.0);
        return check.count(h, 0) && check.ok;
    }
    check.expect("short before cleanup", after, -1.0);
    if (!check.count(h, seeded ? 2 : 1)) return false;
    if (seeded) check.trade(h, 0, "L", close_all_name, true, 1, 1, 101, 3, 103);
    check.trade(h, seeded ? 1 : 0, "Near", close_all_name, false, 1, 3, 103.5, 6, 106);
    return check.ok;
}

bool fresh_trail() {
    Check check{"trail after reopening"};
    Replay h;
    Config c;
    c.initial_capital = 25'000;
    c.default_qty_value = 8;
    c.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
    c.commission_value = 1.2;
    c.slippage = 2;
    c.margin_long = c.margin_short = 1;
    c.process_orders_on_close = true;
    h.configure_pine_strategy(c);
    h.set_syminfo_mintick(.01);
    double before = missing, final = missing;
    h.calls = [&](int i, const Bar&) {
        if (i == 0) {
            h.strategy_entry("E", true, missing, missing, 8);
            h.strategy_exit("X", "E", missing, missing, 150, 100);
        }
        if (i == 2) {
            before = h.live_position_size();
            h.strategy_close_all();
            h.strategy_entry("E2", true, missing, missing, 8);
            h.strategy_exit("X2", "E2", missing, missing, 1, 10);
        }
        if (i == 3) final = h.live_position_size();
    };
    const Bar bars[] = {
        {298.50, 300, 298.30, 300, 100000, 1'000'000},
        {300.80, 301.20, 300.70, 300.90, 100000, 1'900'000},
        {301, 301.90, 300.85, 301.70, 100000, 2'800'000},
        {301.65, 301.80, 300.80, 301.10, 100000, 3'700'000},
    };
    h.run(bars, 4);
    if (!check.completed(h) || !check.expect("before close", before, 8.0, true)
        || !check.count(h, 2)) return false;
    check.trade(h, 0, "E", close_all_name, true, 8, 0, 300.02, 2, 301.68);
    check.trade(h, 1, "E2", "X2", true, 8, 2, 301.72, 3, 301.68);
    check.expect("last position", final, 0.0);
    return check.ok;
}

Bar flat(std::int64_t time, double price = 100) {
    return {price, price, price, price, 1, time};
}

bool minute_bars(Replay& h, Check& check, const std::vector<Bar>& bars) {
    SymInfo market;
    market.mintick = .01;
    market.pointvalue = 1;
    market.qty_step = 0;
    market.timezone = "UTC";
    market.session = "24x7";
    InputsMap inputs;
    const int count = static_cast<int>(bars.size());
    h.run(bars.data(), count, "1", "1", inputs, market);
    return check.completed(h) && check.expect("last calculation", h.last, count - 1, true);
}

int settled(const Replay& h) {
    int count = 0;
    for (int i = 0; i < h.trade_count(); ++i)
        if (!h.get_trade(i).open_at_end) ++count;
    return count;
}

bool drawdown(bool recovered) {
    Check check{recovered ? "opening loss" : "loss on close"};
    Replay h;
    Config c;
    c.default_qty_value = 1000;
    c.process_orders_on_close = true;
    h.configure_pine_strategy(c);
    h.set_pine_risk_max_drawdown(10'000, false);
    h.calls = [&](int i, const Bar&) {
        if (i == 0) h.strategy_entry("A", true, missing, missing, 1000);
        if (i == 2) h.strategy_close_all();
        if (i == 4) h.strategy_entry("B", true, missing, missing, 1000);
    };
    const std::vector<Bar> opening{
        flat(0), {40, 100, 40, 99, 1, 60'000}, {99, 100, 99, 100, 1, 120'000},
        flat(180'000), flat(240'000), flat(300'000),
    };
    const std::vector<Bar> closing{
        flat(0), {100, 100, 40, 40, 1, 60'000}, flat(120'000, 40),
        flat(180'000, 40), flat(240'000, 40),
    };
    if (!minute_bars(h, check, recovered ? opening : closing)) return false;
    check.expect("completed trades", settled(h), 1);
    check.expect("final position", h.live_position_size(), recovered ? 1000.0 : 0.0);
    return check.ok;
}

bool equity_addition(CommissionType fee) {
    const bool cash = fee == CommissionType::CASH_PER_ORDER;
    Check check{cash ? "short addition with cash fee" : "short addition with percentage fee"};
    Replay h;
    Config c;
    c.initial_capital = 1000;
    c.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    c.default_qty_value = 100;
    c.commission_type = static_cast<int>(fee);
    c.commission_value = cash ? 5 : 1;
    c.pyramiding = 2;
    c.process_orders_on_close = true;
    c.margin_long = c.margin_short = 0;
    h.configure_pine_strategy(c);
    h.calls = [&](int i, const Bar&) {
        if (i == 0) h.strategy_entry("A", false, missing, missing, 1);
        if (i == 1)
            h.strategy_entry("B", false, missing, missing, 100, "", "", 0,
                             static_cast<int>(QtyType::PERCENT_OF_EQUITY));
    };
    if (!minute_bars(h, check, {flat(2000), flat(62'000), flat(122'000)})) return false;
    // Rules 17–18, docs/order-machine.md:586–589,620–634.
    // Add 990/100 or 999/101 to the first short. No step is declared, so the
    // size keeps its first six digits, cut down: 999/101 -> 9.89108.
    check.near("final short", h.live_position_size(), cash ? -10.9 : -10.89108);
    return check.ok;
}

bool margin_comment() {
    Check check{"manual close before liquidation"};
    Replay h;
    Config c;
    c.initial_capital = 1000;
    c.process_orders_on_close = true;
    c.margin_long = c.margin_short = 50;
    c.pyramiding = 2;
    h.configure_pine_strategy(c);
    h.calls = [&](int i, const Bar&) {
        if (i == 0) h.strategy_entry("FAKE", true, missing, missing, 1);
        if (i == 1) h.strategy_close("FAKE", "Margin call");
        if (i == 2) {
            h.strategy_entry("HELD", true, missing, missing, 20);
            h.strategy_entry("COMPETING", true, 50, missing, 1);
        }
    };
    if (!minute_bars(h, check, {flat(0), flat(60'000), flat(120'000),
                                {100, 100, 90, 100, 1, 180'000}, flat(240'000)})) return false;
    const int trades = settled(h);
    if (trades < 2) {
        std::cerr << "NOT COMPARED " << check.name << ": expected at least 2 trades, got "
                  << trades << '\n';
        return false;
    }
    check.expect("manual comment", h.get_trade(0).exit_comment, "Margin call");
    if (!(h.live_position_size() < 20)) {
        std::cerr << "FAIL " << check.name << ": expected below 20 units, got "
                  << h.live_position_size() << '\n';
        return false;
    }
    return check.ok;
}

bool daily_cap() {
    Check check{"daily cap on smaller bar"};
    Replay h;
    Config c;
    c.initial_capital = 100'000;
    h.configure_pine_strategy(c);
    h.set_pine_risk_max_intraday_filled_orders(1);
    h.calls = [&](int i, const Bar&) {
        if (i == 0) h.strategy_entry("STOP", true, missing, 105, 1);
    };
    const Bar bars[] = {
        {100, 101, 99, 100, 1, 0}, {100, 101, 99, 100, 1, 60'000},
        {100, 106, 99, 100, 1, 120'000}, {100, 150, 90, 100, 1, 180'000},
    };
    h.run(bars, 4, "1", "2", true, 4, MagnifierDistribution::ENDPOINTS);
    if (!check.completed(h) || !check.count(h, 1)) return false;
    const auto row = h.get_trade(0);
    check.near("stop fill", row.entry_price, 105);
    check.near("cap close", row.exit_price, 106);
    return check.ok;
}

bool stop_sequence() {
    Check check{"mixed stop sequence"};
    Replay h;
    Config c;
    c.pyramiding = 3;
    c.calc_on_order_fills = true;
    h.configure_pine_strategy(c);
    h.fixture_retain_all_events();
    h.calls = [&](int i, const Bar&) {
        if (i != 0) return;
        h.strategy_entry("A", true, missing, 5);
        h.strategy_entry("C", true, missing, 3);
        h.strategy_entry("B", false, missing, 5);
    };
    const Bar bar = flat(1000);
    h.run(&bar, 1, "1", "1");
    if (!check.completed(h)) return false;
    std::vector<std::string> names;
    for (const auto& e : h.native_events(0)) {
        if (!e.command) continue;
        if (const auto* a = std::get_if<native_order::AcceptedEvent>(&*e.command))
            names.push_back(a->request().label);
    }
    if (!check.expect("accepted stops", names.size(), 3U, true)) return false;
    check.expect("first buy", names[0], "A");
    check.expect("second buy", names[1], "C");
    check.expect("sell", names[2], "B");
    return check.ok;
}

bool margin_turn(bool at_close) {
    Check check{at_close ? "margin before closing turn" : "margin before opening turn"};
    Replay h;
    Config c;
    c.initial_capital = 1'000'000.0022196;
    c.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
    c.default_qty_value = 100;
    c.process_orders_on_close = at_close;
    h.configure_pine_strategy(c);
    h.set_syminfo_mintick(.00001);
    h.set_syminfo_metadata("qty_step", .01);
    h.calls = [&](int, const Bar& bar) {
        if (bar.timestamp == 1'743'495'300'000LL) h.strategy_entry("A", true);
        if (bar.timestamp == 1'743'498'900'000LL) h.strategy_entry("B", false);
        if (bar.timestamp == 1'743'508'800'000LL) h.strategy_close_all();
    };
    std::array<Bar, 18> bars{{
        {1.08017, 1.08078, 1.08006, 1.08064, 1, 0},
        {1.08065, 1.08103, 1.08035, 1.08094, 1, 0},
        {1.08094, 1.08151, 1.08079, 1.08108, 1, 0},
        {1.08109, 1.08182, 1.08104, 1.08178, 1, 0},
        {1.08176, 1.08292, 1.08166, 1.08240, 1, 0},
        {1.08241, 1.08245, 1.08166, 1.08228, 1, 0},
        {1.08228, 1.08248, 1.08166, 1.08168, 1, 0},
        {1.08166, 1.08213, 1.08148, 1.08174, 1, 0},
        {1.08178, 1.08186, 1.07902, 1.07969, 1, 0},
        {1.07972, 1.08075, 1.07960, 1.08056, 1, 0},
        {1.08058, 1.08088, 1.08022, 1.08024, 1, 0},
        {1.08025, 1.08084, 1.07982, 1.07982, 1, 0},
        {1.07982, 1.07986, 1.07908, 1.07949, 1, 0},
        {1.07950, 1.07954, 1.07864, 1.07874, 1, 0},
        {1.07873, 1.07892, 1.07783, 1.07826, 1, 0},
        {1.07825, 1.07886, 1.07798, 1.07812, 1, 0},
        {1.07812, 1.07889, 1.07812, 1.07878, 1, 0},
        {1.07880, 1.07906, 1.07830, 1.07902, 1, 0},
    }};
    for (int i = 0; i < 18; ++i) bars[i].timestamp = 1'743'494'400'000LL + i * quarter;
    h.run(bars.data(), 18);
    if (!check.completed(h)) return false;
    // Rules 3a, 4, 16, 19, 21 (docs/order-machine.md:238–246,250–254,578–579,653,769):
    // Margin sells one first. The fixed sale leaves one short for the final close.
    // If the percent opening cut at rounded cost = rounded equity > equity changes, revise both runs together.
    if (!check.count(h, 3)) return false;
    const auto cut = h.get_trade(0);
    const auto rest = h.get_trade(1);
    const auto excess = h.get_trade(2);
    check.expect("liquidated side", cut.is_long, true);
    check.expect("remainder side", rest.is_long, true);
    check.expect("surplus side", excess.is_long, false);
    if (at_close) return check.ok;

    // These next-open values share the percent opening cut at rounded cost = rounded equity > equity; revise both runs together.
    check.expect("liquidated units", cut.qty, 1.0);
    check.near("liquidation price", cut.exit_price, 1.08228);
    check.expect("liquidation comment", cut.exit_comment, "Margin call");
    check.near("remaining units", rest.qty, 925'119.73);
    check.expect("surplus units", excess.qty, 1.0);
    check.near("surplus entry", excess.entry_price, 1.08228);
    return check.ok;
}

struct Split {
    double start, change, closed, opened, end;
};

void compare_split(Check& check, const std::optional<order_action::Plan>& plan,
                   const Split& row) {
    if (!check.expect("available plan", plan.has_value(), true, true)) return;
    check.expect("start", plan->before(), row.start);
    check.expect("closed", plan->close_units(), row.closed);
    check.expect("opened", plan->open_units(), row.opened);
    check.expect("end", plan->after(), row.end);
    check.expect("nonnegative close", plan->close_units() >= 0, true);
    const double signed_close = row.start > 0 ? -plan->close_units() : plan->close_units();
    check.expect("balance", plan->before() + signed_close + plan->open_units(), plan->after());
}

bool transaction_splits() {
    const Split rows[] = {
        {5, 2, 0, 2, 7}, {5, -2, 2, 0, 3}, {5, -5, 5, 0, 0}, {5, -12, 5, -7, -7},
        {-5, -2, 0, -2, -7}, {-5, 2, 2, 0, -3}, {-5, 5, 5, 0, 0}, {-5, 12, 5, 7, 7},
        {0, 3, 0, 3, 3}, {0, -3, 0, -3, -3}, {5, 0, 0, 0, 5},
    };
    Check check{"signed transaction"};
    for (const auto& row : rows) {
        check.name = "from " + std::to_string(row.start) + " by " + std::to_string(row.change);
        const auto plan = order_action::plan(row.start, order_action::Transact{row.change});
        compare_split(check, plan, row);
        if (plan) check.expect("no effect", plan->no_effect(), row.change == 0);
    }
    return check.ok;
}

bool small_remainders() {
    using namespace order_action;
    constexpr double u = std::numeric_limits<double>::denorm_min();
    Check check{"smallest opening"};
    compare_split(check, plan(0, Transact{u}), {0, u, 0, u, u});
    check.name = "smallest reduction";
    compare_split(check, plan(2 * u, Reduce{u}), {2 * u, -u, u, 0, u});
    check.name = "exact small offset";
    compare_split(check, plan(2 * u, Transact{-2 * u}), {2 * u, -2 * u, 2 * u, 0, 0});
    check.name = "one step below flat";
    const double sale = std::nextafter(1.0, 0.0);
    compare_split(check, plan(1, Transact{-sale}), {1, -sale, sale, 0, 0x1p-53});
    return check.ok;
}

bool mirrored_splits() {
    using namespace order_action;
    Check check{"mirrored amounts"};
    for (double p : {.25, 1.0, 5.0, 100.0}) {
        for (double q : {0.0, .125, 1.0, 7.0, 200.0}) {
            const auto pair = [&](const char* name, auto positive, auto negative) {
                check.name = std::string(name) + " from " + std::to_string(p)
                    + " by " + std::to_string(q);
                const auto a = plan(p, positive);
                const auto b = plan(-p, negative);
                if (!check.expect("same validity", a.has_value(), b.has_value(), true)
                    || !check.expect("available plans", a.has_value(), true, true)) return;
                check.expect("close magnitude", a->close_units(), b->close_units());
                check.expect("opposite openings", a->open_units(), -b->open_units());
                check.expect("opposite balances", a->after(), -b->after());
            };
            pair("reduction", Reduce{q}, Reduce{q});
            pair("addition", Transact{q}, Transact{-q});
            pair("opposing order", Transact{-q}, Transact{q});
        }
    }
    return check.ok;
}
} // namespace

int main() {
    std::cerr.precision(std::numeric_limits<double>::max_digits10);
    bool ok = true;
    const Batch batches[] = {
        {"one slot", true, "x", "y", missing, 1, missing, 1, false},
        {"one slot from short", false, "y", "x", 5, 2.5, 4, 1, false},
        {"withdraw first", true, "x", "y", 3, 2, 4.5, 1, true},
        {"two slots", true, "x", "y", 3, 2, 4.5, 2, false},
    };
    for (const auto& b : batches) ok &= named_close(b);
    for (bool buy : {true, false}) {
        ok &= repeated_turn(buy, false);
        ok &= repeated_turn(buy, true);
    }
    const Bracket brackets[] = {
        {"long to short, both", true, .50, 100.60, 99.40, 101, 99,
         {"LIM", 3, 99.50}, {"STP", 3, 100.50}, 0, 0, 0},
        {"short to long, both", false, .50, 100.60, 99.40, 101, 99,
         {"STP", 3, 99.50}, {"LIM", 3, 100.50}, 0, 0, 0},
        {"long to short, separate bars", true, .25, 100.23, 99.65, 100.35, 99.77,
         {"LIM", 3, 99.75}, {"STP", 4, 100.25}, -.5, 0, 0},
        {"short to long, separate bars", false, .25, 100.35, 99.77, 100.23, 99.65,
         {"LIM", 3, 100.25}, {"STP", 4, 99.75}, .5, 0, 0},
        {"long to short, cleanup", true, .75, 100.73, 99.27, 100.85, 99.27,
         {"STP", 4, 100.75}, {close_all_name, 6, 100}, -1, -.5, -.5},
        {"short to long, cleanup", false, .75, 100.73, 99.27, 100.73, 99.15,
         {"STP", 4, 99.25}, {close_all_name, 6, 100}, 1, .5, .5},
    };
    for (const auto& b : brackets) ok &= half_exits(b);
    ok &= reentry(Change::overlap, "turn at close");
    ok &= reentry(Change::on_fill, "offer after close fills");
    ok &= reentry(Change::add, "turn after reducing two lots");
    ok &= reentry(Change::reverse, "plain reversal");
    ok &= reentry(Change::close, "close alone");
    ok &= reentry(Change::reopen, "reopen with a new name");
    ok &= reentry(Change::all_gate, "flat gate after closing all");
    ok &= reentry(Change::named_gate, "flat gate after named close");
    ok &= offers(Offers::cancel_all, "cancel all before offers");
    ok &= offers(Offers::close_all, "close all before offers");
    ok &= offers(Offers::withdraw, "withdraw at placement");
    ok &= offers(Offers::single, "single offer");
    ok &= offers(Offers::later, "withdraw on next bar");
    ok &= offers(Offers::guarded, "cancel guard then withdraw offer");
    ok &= fresh_trail();
    ok &= drawdown(true);
    ok &= drawdown(false);
    ok &= equity_addition(CommissionType::CASH_PER_ORDER);
    ok &= equity_addition(CommissionType::PERCENT);
    ok &= margin_comment();
    ok &= daily_cap();
    ok &= stop_sequence();
    ok &= margin_turn(false);
    ok &= margin_turn(true);
    ok &= transaction_splits();
    ok &= small_remainders();
    ok &= mirrored_splits();
    return ok ? 0 : 1;
}
