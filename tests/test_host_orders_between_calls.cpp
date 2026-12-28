// SPDX-License-Identifier: Apache-2.0
// An order that a host sends beside its script can trade between the script's calls and the turn of their orders: at
// once behind them, or at the next opening ahead of them. Then the calls are made again on the position that it leaves,
// as if it had traded ahead of all of them (docs/order-machine.md, "Into the book"). So the same calculation with the
// host's trade ahead of its calls says what the script's orders have to do here. All prices are made up.
//
// Red before: only the orders that still waited were measured again. A call that had made no order was not asked, and
// what the calls had done to each other stood as it was.
#include "host_order_scenes.hpp"

#include <cmath>
#include <cstdint>
#include <iterator>

namespace {
using namespace host_order_scenes;
using Do = void (*)(Host&);

struct Call { const char* name; Do make; };
struct Own { const char* name; double units; }; // 0: it closes all that is held
struct Held { const char* name; Do enter; int side = 1; Do earlier = nullptr; }; // on bar 0, and on bar 1
struct Case {
    Setup setup;
    const Held* held;
    const Own* own;
    std::vector<const Call*> calls;
};

enum Way { Ahead, Behind, BehindTheFirst, SentAhead, Resting };
const char* const way_names[]{"at once, ahead of the calls", "at once, behind the calls", "at once, behind the first call",
                              "sent ahead of the calls, trades at the next opening",
                              "waits since the bar before, met at the next opening"};

// Bar 2 opens at 120 and bar 3 at 130. The orders `x` and `g0` wait far away since bar 1.
std::string play(const Case& one, Way way) {
    const auto send = [&one](Host& h, bool waits) {
        const double units = one.own->units;
        const bool buys = units > 0 || (units == 0 && one.held->side < 0);
        const no::Trigger met = buys ? no::Trigger{no::Stop{125}} : no::Trigger{no::Limit{125}};
        const no::Trigger trigger = waits ? met : no::Trigger{no::Market{}};
        h.send("own", units != 0 ? Host::order(no::Transact{units}, trigger) : Host::flatten(trigger));
    };
    const Scene scene{"", one.setup, steps, [&](Host& h, int bar) {
        if (bar == 0) one.held->enter(h);
        if (bar == 1) {
            h.enter("x", 1, 5);
            h.enter("g0", 1, 6, none, "g");
            if (one.held->earlier) one.held->earlier(h);
            if (way == Resting) send(h, true);
        }
        if (bar != 2) return;
        if (way == Ahead || way == SentAhead) send(h, false);
        if (way == Ahead) h.at_once("own");
        for (std::size_t i = 0; i < one.calls.size(); ++i) {
            one.calls[i]->make(h);
            if (way == BehindTheFirst && i == 0) {
                send(h, false);
                h.at_once("own");
            }
        }
        if (way == Behind) {
            send(h, false);
            h.at_once("own");
        }
    }, ""};
    Host host(scene);
    // The rows of the script alone: the host's order has another place and another price in each way.
    const auto log = host.play() + ", ";
    std::string rows;
    for (std::size_t from = 0; from < log.size();) {
        const auto end = log.find(", ", from) + 2;
        const auto row = log.substr(from, end - from);
        if (row.find("own ") == std::string::npos) rows += row;
        from = end;
    }
    return rows;
}

std::string words(const Case& one, Way way) {
    std::string told = std::string(one.setup.any ? "any" : "fifo") + (one.setup.on_close ? ", on the close" : "")
        + "; held: " + one.held->name + "; ";
    for (const auto* call : one.calls) told += std::string(call->name) + " | ";
    return told + "the host " + one.own->name + ", " + way_names[way];
}

struct Row {
    const char* name;
    Setup setup;
    double holds; // the whole position at the end
    Held held;
    Own own;
    std::vector<Call> calls;
};
const std::vector<Row> seven{
    {"a cancel between two calls", fifo, -1, {"3", [](Host& h) { h.enter("a", 3); }}, {"closes 3", 0},
     {{"close_all", [](Host& h) { h.strategy_close_all(); }}, {"cancel", [](Host& h) { h.strategy_cancel("x"); }},
      {"sell 1", [](Host& h) { h.enter("t", -1); }}}},
    {"an entry that the limit on the position leaves no units at first", fifo, 3,
     {"3 of 3", [](Host& h) { h.set_pine_risk_max_position_size(3); h.enter("a", 3); }}, {"sells 1", -1},
     {{"buy 1", [](Host& h) { h.enter("b", 1); }}}},
    {"a limit that is set between two calls of one id", fifo, 3, {"3", [](Host& h) { h.enter("a", 3); }},
     {"sells 1", -1},
     {{"buy 1", [](Host& h) { h.enter("a", 1); }},
      {"limit 3", [](Host& h) { h.set_pine_risk_max_position_size(3); }}, {"buy 1", [](Host& h) { h.enter("a", 1); }}}},
    {"a close of everything behind the close of one entry, any", any, 2,
     {"3 and 3", [](Host& h) { h.enter("a", 3); h.enter("b", 3); }}, {"sells 1", -1},
     {{"close a", [](Host& h) { h.strategy_close("a"); }}, {"close_all", [](Host& h) { h.strategy_close_all(); }}}},
    {"a close of everything behind an entry against it", fifo, -1, {"3", [](Host& h) { h.enter("a", 3); }},
     {"sells 5", -5},
     {{"sell 1", [](Host& h) { h.enter("s", -1); }}, {"close_all", [](Host& h) { h.strategy_close_all(); }}}},
    {"one id four times", fifo, -8, {"3", [](Host& h) { h.enter("a", 3); }}, {"closes 3", 0},
     {{"sell 1", [](Host& h) { h.enter("s", -1); }}, {"sell 3", [](Host& h) { h.enter("s", -3); }},
      {"sell 4", [](Host& h) { h.enter("s", -4); }}, {"sell 5", [](Host& h) { h.enter("s", -5); }}}},
    {"an entry whose units below zero turn round", fifo, 1, {"1", [](Host& h) { h.enter("a", 1); }}, {"closes 1", 0},
     {{"buy 2", [](Host& h) { h.enter("b", 2); }}, {"limit 1", [](Host& h) { h.set_pine_risk_max_position_size(1); }},
      {"buy 1", [](Host& h) { h.enter("b", 1); }}, {"buy 1", [](Host& h) { h.enter("b", 1); }}}},
};

// Cases that take more than the calls of one calculation.
const std::vector<Row> more{
    {"a renewed stop-limit arms before the host's sale", fifo, 2,
     {"3 and a stop-limit", [](Host& h) { h.enter("a", 3); }, 1,
      [](Host& h) { h.enter("p", 1, 105, 125); }}, {"sells 1", -1},
     {{"renew p", [](Host& h) { h.enter("p", 1, 105, 125); }}}},
    // Both the standing orders and their labels have to survive undoing the cancellation.
    {"cancel the older limits before the host sells", fifo, 2,
     {"3", [](Host& h) { h.enter("a", 3); }}, {"sells 1", -1},
     {{"cancel all", [](Host& h) { h.strategy_cancel_all(); }}}},
    // The close puts the exit to sleep before its own order is written. An assertion build sees whether the exit is awake
    // again once the call is taken back.
    {"close one with an exit before the host sells", fifo, 1,
     {"3 with a distant exit", [](Host& h) { h.enter("a", 3); }, 1,
      [](Host& h) { h.leave("y", "a", 500, none); }}, {"sells 1", -1},
     {{"close 1 of a", [](Host& h) { h.strategy_close("a", "", 1); }}}},
    // The stop at 115 is met on the way to 120, so p has a newer ticket than q and still stands ahead of it.
    {"a stop-limit armed ahead of a later order", fifo, 2,
     {"3, a stop-limit and a later limit", [](Host& h) { h.enter("a", 3); }, 1,
      [](Host& h) { h.enter("p", 1, 105, 115); h.enter("q", 1, 4); }}, {"sells 1", -1},
     {{"cancel x", [](Host& h) { h.strategy_cancel("x"); }}}},
    // An order renewal between two exit changes must not lose either exit's previous prices.
    {"move an exit and renew a limit before the host sells", fifo, 2,
     {"3 with a distant exit", [](Host& h) { h.enter("a", 3); }, 1,
      [](Host& h) { h.leave("y", "a", 500, none); }}, {"sells 1", -1},
     {{"move y", [](Host& h) { h.leave("y", "a", 501, none); }},
      {"renew x", [](Host& h) { h.enter("x", 1, 5); }},
      {"move y again", [](Host& h) { h.leave("y", "a", 502, none); }}}},
    // A close that was called twice sleeps, since its first call has taken all in the book. The host's order wakes it, so
    // the sale counts on it and has its own two units.
    {"an older close that the host's order wakes, any", any, -2,
     {"3, closed twice", [](Host& h) { h.enter("a", 3); }, 1,
      [](Host& h) { h.strategy_close_all(); h.strategy_close_all(); }}, {"sells 1", -1},
     {{"sell 2", [](Host& h) { h.enter("s", -2); }}}},
    // The cancel begins the book anew, so the purchase closes nothing of the sale ahead of it. An order of the host
    // that finds nothing between the two changes nothing there.
    {"an order of the host that finds nothing behind a cancel", fifo, 1, {"nothing", [](Host&) {}}, {"closes all", 0},
     {{"sell 1 and cancel", [](Host& h) { h.enter("t", -1); h.strategy_cancel("x"); }},
      {"buy 2", [](Host& h) { h.enter("b", 2); }}}},
};

int play_rows(const std::vector<Row>& rows) {
    int good = 0, all = 0;
    for (const auto& row : rows) {
        Case one{row.setup, &row.held, &row.own, {}};
        for (const auto& call : row.calls) one.calls.push_back(&call);
        std::ostringstream end;
        end << "holds " << row.holds << ',';
        const auto wanted = play(one, Ahead);
        for (const Way way : {Ahead, Behind, BehindTheFirst, SentAhead, Resting}) {
            const auto got = play(one, way);
            ++all;
            if (got == wanted && got.find(end.str()) != std::string::npos) ++good;
            else std::cerr << "FAIL " << row.name << ", " << way_names[way] << "\n  got:  " << got << "\n  want: "
                           << wanted << "with " << end.str() << '\n';
        }
    }
    std::cout << good << " of " << all << " scenes\n";
    return good == all ? 0 : 1;
}

// An id has one side here: two calls of one calculation with both sides under one id end the run.
const Call kinds[]{
    {"buy a 1", [](Host& h) { h.enter("a", 1); }},
    {"buy b 2", [](Host& h) { h.enter("b", 2); }},
    {"sell s 1", [](Host& h) { h.enter("s", -1); }},
    {"sell t 2", [](Host& h) { h.enter("t", -2); }},
    {"order: sell 1", [](Host& h) { h.strategy_order("o", false, 1); }},
    {"order: buy 1", [](Host& h) { h.strategy_order("p", true, 1); }},
    {"close a", [](Host& h) { h.strategy_close("a"); }},
    {"close half of a", [](Host& h) { h.strategy_close("a", "", none, 50); }},
    {"close all", [](Host& h) { h.strategy_close_all(); }},
    {"cancel x", [](Host& h) { h.strategy_cancel("x"); }},
    {"cancel b", [](Host& h) { h.strategy_cancel("b"); }},
    {"cancel all", [](Host& h) { h.strategy_cancel_all(); }},
    {"limit 3", [](Host& h) { h.set_pine_risk_max_position_size(3); }},
    {"limit 1", [](Host& h) { h.set_pine_risk_max_position_size(1); }},
    {"long alone", [](Host& h) { h.set_pine_risk_direction(1); }},
    {"exit y of a, far", [](Host& h) { h.leave("y", "a", 500, none); }},
    {"exit y of a, met", [](Host& h) { h.leave("y", "a", none, 135); }},
    {"exit z of all, met", [](Host& h) { h.leave("z", "", none, 135); }},
    {"exit z of b, far", [](Host& h) { h.leave("z", "b", 500, none); }},
    {"x at another limit", [](Host& h) { h.enter("x", 1, 7); }},
    {"x at market", [](Host& h) { h.enter("x", 1); }},
    {"g1 in the group of g0", [](Host& h) { h.enter("g1", 1, 8, none, "g"); }},
    {"buy c 3 at a stop, met", [](Host& h) { h.enter("c", 3, none, 125); }},
    {"sell d 3 at a limit, met", [](Host& h) { h.enter("d", -3, 125); }},
};
const Held held[]{
    {"3", [](Host& h) { h.enter("a", 3); }},
    {"3 and 2", [](Host& h) { h.enter("a", 3); h.enter("b", 2); }},
    {"-3", [](Host& h) { h.enter("a", -3); }, -1},
    {"nothing", [](Host&) {}},
};
const Own owns[]{{"closes all", 0}, {"sells 1", -1}, {"sells 5", -5}, {"buys 2", 2}, {"buys 5", 5}};
const Setup setups[]{fifo, any, on_close};

// Up to four calls of these kinds, by dice that fall the same on every computer.
int play_kinds() {
    std::uint64_t state = 1806;
    const auto below = [&state](std::size_t bound) {
        state = state * 6364136223846793005ULL + 1442695040888963407ULL;
        return static_cast<std::size_t>((state >> 33) % bound);
    };
    constexpr int all = 1500;
    int good = 0;
    for (int i = 0; i < all; ++i) {
        Case one{setups[below(std::size(setups))], &held[below(std::size(held))], &owns[below(std::size(owns))], {}};
        for (auto left = 1 + below(4); left; --left) one.calls.push_back(&kinds[below(std::size(kinds))]);
        const auto wanted = play(one, Ahead);
        bool same = true;
        for (const Way way : {Behind, SentAhead, Resting}) {
            if (way == Resting && one.setup.on_close) continue; // no close of a bar meets its price
            const auto got = play(one, way);
            if (got == wanted) continue;
            if (same && i - good < 10)
                std::cerr << "FAIL " << words(one, way) << "\n  got:  " << got << "\n  want: " << wanted << '\n';
            same = false;
        }
        good += same;
    }
    std::cout << good << " of " << all << " rows of calls\n";
    return good == all ? 0 : 1;
}

// The host's order trades ahead of the calls here, in a run of single trades. What an earlier calculation has called
// twice counts no more then. Red before: the entry closed one unit alone and opened four, since a sale of two that had
// lost its place on bar 1 was still in the position that it went by.
constexpr Setup trades{false, false, false, 0, 0, 1, false, false, true};
const Prices back{{100, 100, 100, 100}, {110, 110, 110, 110}, {120, 120, 120, 120},
                  {130, 130, 130, 130}, {115, 116, 100, 105}, {100, 100, 100, 100}};
// The old stop arms at the opening before the host sells. On the way back down the buying limit trades
// without another touch of the stop. Cancelling an unrelated order must not undo that first touch.
void arm(Host& h, int bar, bool cancel) {
    if (bar == 0) h.enter("a", 3);
    if (bar == 1) {
        h.enter("p", 1, 105, 125);
        h.enter("x", 1, 5);
    }
    if (bar != 2) return;
    h.send("own", Host::order(no::Transact{-1}));
    h.enter("p", 1, 105, 125);
    h.enter("p", 1, 105, 125);
    if (cancel) h.strategy_cancel("x");
}
const char* const armed = "1 a 0/3@110, 3 own 1/0@130, 4 p 0/1@105, holds 3, 1 a 110>130 own 3=20";
const std::vector<Scene> earlier_calls{
    {"twice renewed stop-limit", fifo, back, [](Host& h, int bar) { arm(h, bar, false); }, armed},
    {"twice renewed stop-limit and a cancel", fifo, back, [](Host& h, int bar) { arm(h, bar, true); }, armed},
    {"an id called twice two bars ahead of the host's order", trades, steps, [](Host& h, int bar) {
        if (bar == 1) { h.enter("s", -2); h.enter("s", -2, none, none, "g"); }
        if (bar != 3) return;
        h.send("own", Host::order(no::Transact{5}));
        h.at_once("own");
        h.enter("t", -6);
    }, "2 s 0/-2@120, 3 own 2/3@130, 4 t 3/-6@140, holds -6, -2 s 120>130 own 3=-20, 3 own 130>140 t 4=30"},
    // The host takes an order of its own back behind the calls. They are made again all the same: half of 3, in whole
    // units. One of the script's would come back with them, so there they stay as they are: half of 4.
    {"the host takes back an older order of its own, then another one trades", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 4);
        if (bar != 1) return;
        h.send("far", Host::order(no::Transact{1}, no::Limit{50}));
        h.strategy_close("a", "", none, 50);
        h.cancel_where("far", NativeRequestField::Label);
        h.send("own", Host::reduce(1));
        h.at_once("own");
    }, "1 a 0/4@110, 1 own 1/0@110, 2 close 1/0@120, far cancelled, holds 2, 1 a 110>110 own 1=0, "
       "1 a 110>120 close 2=10"},
    {"the host takes back an order of the script, then its own one trades", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 4);
        if (bar != 1) return;
        h.enter("x", 1, 5);
        h.strategy_close("a", "", none, 50);
        h.cancel_where("x", NativeRequestField::Label);
        h.send("own", Host::reduce(1));
        h.at_once("own");
    }, "1 a 0/4@110, 1 own 1/0@110, 2 close 2/0@120, holds 1, 1 a 110>110 own 1=0, 2 a 110>120 close 2=20"},
};

// The host closes o at the next open, ahead of the script's close_all.
// The stop-limit t is still waiting. Its three-tick exit must follow it
// into the new position even though the book was flat in between.
struct ExitAfterFlatten final : source::PineStrategyHost {
    int calculation = 0;

    ExitAfterFlatten() {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.pyramiding = 2;
        config.margin_long = config.margin_short = 0;
        config.close_entries_rule_any = true;
        config.calc_on_every_history_tick = true;
        config.varip_storage = source::PineVaripStorage::OutsideStore;
        configure_pine_strategy(config);
        set_syminfo_mintick(1); // No fixed quantity step.
    }

    void on_source_bar(const Bar&) override {
        switch (calculation++) {
        case 0: // 102
            strategy_entry("t", false, 100, 97, 1.25);
            strategy_order("o", true, 1, 98);
            strategy_exit("x", "", none, none, none, none, none, none, "", none, "", 3);
            break;
        case 1: // 103
            strategy_exit("y", "", none, none, none, none, none, none, "", 0.5, "", 6, 2);
            break;
        case 3: // 100, after o bought at 98
            submit({no::Flatten{}, "own", ""});
            strategy_close_all();
            break;
        case 5: // 96, after the host sold at 97
            strategy_close_all();
            break;
        }
    }

    int play() {
        Bar bars[]{{102, 103, 98, 100, 1, minute}, {97, 101, 96, 97, 1, 2 * minute}};
        run(bars, 2, "1", "1");
        std::ostringstream got;
        for (int i = 0; i < static_cast<int>(closed_trade_count()); ++i) {
            const auto t = closed_trade(i);
            got << (t.is_long ? t.qty : -t.qty) << ' ' << t.entry_id << '@' << t.entry_price
                << " bar " << closed_trade_entry_bar_index(i) << " to " << t.exit_id << '@' << t.exit_price
                << " bar " << closed_trade_exit_bar_index(i) << ", ";
        }
        got << "holds " << signed_position_size() + 0.0;
        const char* want = "1 o@98 bar 0 to own@97 bar 1, -1.25 t@100 bar 1 to x@97 bar 1, holds 0";
        if (last_error().empty() && got.str() == want) return 0;
        std::cerr << "FAIL exit of a waiting entry after the host closes the position\n  got:  " << got.str()
                  << ' ' << last_error() << "\n  want: " << want << '\n';
        return 1;
    }
};
} // namespace

int main() {
    return play_rows(seven) | play_rows(more) | play_kinds() | host_order_scenes::play(earlier_calls)
        | ExitAfterFlatten().play();
}
