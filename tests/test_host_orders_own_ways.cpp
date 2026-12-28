// SPDX-License-Identifier: Apache-2.0
// Where the native orders beside a script trade otherwise than in version 1.16.0. That version
// gave the script's order its turn first at one price, also when the host had sent its order
// before, and half a tick before its price was reached. It refused every opening of the host at its
// turn. Now one queue holds the orders of both: the way decides, and at one price the order of
// sending.
#include "host_order_scenes.hpp"

#include <orders/call.hpp>
#include <pineforge/save/run.hpp>

#include <algorithm>
#include <deque>
#include <exception>
#include <stdexcept>

namespace {
using namespace host_order_scenes;
using no::Limit;
using no::Stop;
using no::Trail;

constexpr Setup trades{false, false, false, 0, 0, 1, false, false, true};
constexpr Setup trades_on_close{false, true, false, 0, 0, 1, false, false, true};
constexpr Setup slips_on_close{false, true, false, 1};
constexpr Setup slips_on_the_last_trade{false, true, false, 1, 0, 1, false, false, true};
constexpr Setup each_day{false, false, false, 0, 0, 1, false, false, false, true};
constexpr Setup a_tick_more{false, false, false, 0, 1}; // than its level is what each limit needs
constexpr Setup smaller_bars{false, false, false, 0, 0, 1, false, true};

// This script may hold 5 units. With 3 of its own and 9 of the host's its next entry opens 7 below
// zero (tests/test_units_below_zero.cpp), so the lots are 3, 9 and -7, and the position is 5.
void below_zero(Host& h, int bar) {
    h.set_pine_risk_max_position_size(5);
    if (bar == 0) h.enter("a", 3);
    if (bar == 1) h.send("own", Host::order(no::Transact{9}));
    if (bar == 2) h.enter("b", 1);
}
const std::string lots_3_9_and_7_below = "1 a 0/3@110, 2 own 0/9@120, 3 b 0/-7@130, ";

// The script is 3 short. The host closes that and sells 2, both at one opening. The purchase comes first.
void batch_of_two(Host& h, int bar) {
    if (bar == 0) h.enter("a", -3);
    if (bar != 1) return;
    auto one = Host::flatten(), two = Host::order(no::Transact{-2});
    one.batch = two.batch = 7;
    h.send("one", one);
    h.send("two", two);
}

// The first lot of the cohort comes at 100 and goes at 102, and the trail four behind keeps 102 as its best price. If it
// counts the 110 behind that, the lot of 107 goes at 105. If not, that lot stays.
const Prices up_to_110{{100, 100, 100, 100}, {100, 100, 100, 100}, {102, 102, 102, 102},
                       {110, 110, 110, 110}, {107, 107, 107, 107}, {105, 105, 105, 105}};
const Prices turns_at_110{{100, 100, 100, 100}, {100, 100, 100, 100}, {102, 102, 102, 102},
                          {102, 110, 101, 104}, {107, 107, 107, 107}, {105, 105, 105, 105}};
// The same way up to 110. Behind it a lot of 105 goes at 103 if the trail has counted 108, and stays if it hasn't.
const Prices down_to_103{{100, 100, 100, 100}, {100, 100, 100, 100}, {102, 102, 102, 102},
                         {102, 110, 101, 104}, {105, 105, 105, 105}, {103, 103, 103, 103}};
// A limit at 110 behind a stop at 114 trades exactly at the close. If the trail counts that, the lot goes at 105.
const Prices closes_at_110{{100, 100, 100, 100}, {100, 100, 100, 100}, {102, 102, 102, 102},
                           {102, 114, 102, 110}, {107, 107, 107, 107}, {105, 105, 105, 105}};
// Five still bars for each one of the chart.
const Prices down_from_an_opening_of_its_own = [] {
    Prices all;
    for (const double price : {100., 100., 102., 104., 104.})
        for (int i = 0; i < 5; ++i) all.push_back({price, price, price, price});
    return all;
}();
// Bar 3 goes from 110 straight down to 101, and in the next row bar 2 from 100 straight up to 130.
const Prices down_from_110{{100, 100, 100, 100}, {100, 100, 100, 100}, {102, 102, 102, 102}, {110, 110, 101, 101}};
const Prices up_to_130{{100, 100, 100, 100}, {100, 100, 100, 100}, {100, 130, 100, 130}, {130, 130, 130, 130}};
const Prices up_then_103{{100, 100, 100, 100}, {100, 100, 100, 100}, {100, 110, 100, 110}, {105, 105, 105, 105},
                         {103, 103, 103, 103}};
// Bar 1 goes up to 112, down to 104 and closes at 108. In the next row bar 2 does the same at 102, 95 and 97.
const Prices up_to_108{{110, 110, 110, 110}, {110, 112, 104, 108}};
const Prices down_to_95{{100, 100, 100, 100}, {100, 100, 100, 100}, {100, 102, 95, 97}, {100, 100, 100, 100}};
// Bar 2 goes from 89 straight up to 97.
const Prices turns_at_94{{100, 100, 100, 100}, {89, 89, 89, 89}, {89, 97, 89, 97}, {97, 97, 97, 97}};
// Two bars of the chart, five still ones each.
const Prices ends_at_96 = [] {
    Prices all;
    for (const double price : {100., 100., 100., 100., 100., 94., 94., 94., 94., 96.})
        all.push_back({price, price, price, price});
    return all;
}();
// The same. The chart opens its second one at 114, and the first smaller bar there at 116.
const Prices on_from_116 = [] {
    Prices all;
    for (const double price : {114., 114., 114., 114., 114., 116., 116., 119., 114., 114.})
        all.push_back({price, price, price, price});
    return all;
}();
void cohort_with_a_trail(Host& h, int bar) {
    if (bar == 0) { h.buy_for_cohort("one"); h.send("trail", h.of_cohort(Trail{4, std::nullopt})); }
    if (bar == 1) h.send("all", h.of_cohort());
}
// The second lot is bought in the calculation behind the 102, and a target older than the trail takes it at 110.
void older_target(Host& h, int bar) {
    if (bar == 0) h.send("out", h.of_cohort(Limit{110}));
    cohort_with_a_trail(h, bar);
    if (bar == 2) { h.buy_for_cohort("two"); h.at_once("two"); }
    if (bar == 3) h.buy_for_cohort("three");
}
const std::string lot_sold_at_105 =
    "1 one 0/1@100, 2 all 1/0@102, 2 two 0/1@102, 3 out 1/0@110, 4 three 0/1@107, 5 trail 1/0@105, holds 0, "
    "1 one 100>102 all 2=2, 1 two 102>110 out 3=8, 1 three 107>105 trail 5=-2";

// This script may lose on one day. It is 3 short, and the day of bar 2 ends 30 lower. So the account closes that
// at the next opening. Its order goes with the newest batch that waits, and that is the host's.
void batch_behind_a_lost_day(Host& h, int bar, no::Request one, no::Request two) {
    h.set_pine_risk_max_cons_loss_days(1);
    if (bar == 0) h.enter("a", -3);
    if (bar != 2) return;
    one.batch = two.batch = 7;
    h.send("one", one);
    h.send("two", two);
}

// This script calculates behind its fills. Its two entries hold 10,000 units at 110, which need 1,100,000, and there
// are 1,000,000. What is missing is worth 909 units, and a margin call of four times as many waits as the script
// calculates. It sends an exit whose stop is met already.
void exit_behind_a_call(Host& h, int bar) {
    if (bar == 0) {
        h.enter("a", 8000);
        h.enter("b", 2000);
    }
    if (bar == 1 && h.live_position_size() == 10000) h.leave("x", "a", none, 120);
}
// "A sale sized before a margin cut can still sell the whole original size and leave a short" (docs/order-machine.md,
// rule 21).
const std::string sells_what_it_was_sized_for =
    "1 a 0/8000@110, 1 b 0/2000@110, 1 close 3636/0@110, 1 x 6364/-1636@110, holds -1636, "
    "3636 a 110>110 close 1=0, 4364 a 110>110 x 1=0, 2000 b 110>110 x 1=0";

// The stop of this exit is met as it is sent, and it is for one half of `b`. The close of `b` behind it puts it to
// sleep: "All exits of the scope's lots fall asleep" (the same page, rule 7). So at the next opening the close has the
// turn alone. Under this rule it takes the oldest lot.
void exit_of_a_half(Host& h, int bar) {
    if (bar == 0) { h.enter("a", 4); h.enter("b", 4); }
    if (bar == 1) { h.names.insert("x"); h.strategy_exit("x", "b", none, 125, none, none, none, 50); }
}
void close_of_b(Host& h, int bar) {
    if (bar == 1) h.strategy_close("b");
}
const std::string closes_b = "1 a 0/4@110, 1 b 0/4@110, 2 close 4/0@120, holds 4, 4 a 110>120 close 2=40";

// This script may lose on one day. It is 3 short, and the day of bar 2 ends 30 lower, so the account closes that at the
// next opening. Behind that the host buys one.
void host_buys_behind_a_limit(Host& h, int bar) {
    h.set_pine_risk_max_cons_loss_days(1);
    if (bar == 0) h.enter("a", -3);
    if (bar == 3) h.send("own", Host::order(no::Transact{1}));
}
const std::string buys_behind_a_limit = "1 a 0/-3@110, 3 close 3/0@115, 4 own 0/1@95, ";

const std::vector<Scene> scenes{
    // The way comes to the host's price first.
    {"a limit half a tick before the script's", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.leave("x", "a", 121, none); h.send("own", Host::reduce(1, Limit{120.6})); }
    }, "1 a 0/3@110, 2 own 1/0@120.6, 2 x 2/0@121, holds 0, 1 a 110>120.6 own 2=10.6, 2 a 110>121 x 2=22"},
    {"a stop half a tick before the script's", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.leave("x", "a", none, 115); h.send("own", Host::reduce(1, Stop{115.4})); }
    }, "1 a 0/3@110, 2 own 1/0@115.4, 2 x 2/0@115, holds 0, 1 a 110>115.4 own 2=5.4, 2 a 110>115 x 2=10"},

    // One price for both, and the host has sent its order first.
    {"the host's limit, then the script's at its price", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1, Limit{121})); h.leave("x", "a", 121, none); }
    }, "1 a 0/3@110, 2 own 1/0@121, 2 x 2/0@121, holds 0, 1 a 110>121 own 2=11, 2 a 110>121 x 2=22"},
    {"the host's stop, then the script's at its price", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1, Stop{115})); h.leave("x", "a", none, 115); }
    }, "1 a 0/3@110, 2 own 1/0@115, 2 x 2/0@115, holds 0, 1 a 110>115 own 2=5, 2 a 110>115 x 2=10"},
    {"the host sells at a stop, then the script buys at a limit there", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1, Stop{115})); h.enter("b", 2, 115); }
    }, "1 a 0/3@110, 2 own 1/0@115, 2 b 0/2@115, holds 4, 1 a 110>115 own 2=5"},
    {"the host sells at a limit, then the script buys at a stop there", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1, Limit{121})); h.enter("b", 2, none, 121); }
    }, "1 a 0/3@110, 2 own 1/0@121, 2 b 0/2@121, holds 4, 1 a 110>121 own 2=11"},
    {"the host's stop, then a turn of the script at its price", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1, Stop{115})); h.enter("t", -2, none, 115); }
    }, "1 a 0/3@110, 2 own 1/0@115, 2 t 2/-2@115, holds -2, 1 a 110>115 own 2=5, 2 a 110>115 t 2=10"},

    // The host opens a position too. The script's exits and closes take those units like its own.
    {"the host opens at market", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.send("own", Host::order(no::Transact{2}));
        if (bar == 2) h.strategy_close_all();
    }, "1 own 0/2@110, 3 close 2/0@130, holds 0, 2 own 110>130 close 3=40"},
    {"the host turns the script's position", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::order(no::Transact{-5}));
    }, "1 a 0/3@110, 2 own 3/-2@120, holds -2, 3 a 110>120 own 2=30"},
    {"the host opens between two ticks, and an exit of the script takes that, too", fifo, paths,
     [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.leave("x", "", 121, none); h.send("own", Host::order(no::Transact{2}, Stop{120.6})); }
    }, "1 a 0/3@110, 2 own 0/2@120.6, 2 x 3/0@121, 2 x 2/0@121, holds 0, 3 a 110>121 x 2=33, "
       "2 own 120.6>121 x 2=0.8"},
    // A trail only closes, also one that names units. With nothing held it ends without a trade, as
    // in a native program.
    {"a trail of the host opens nothing", fifo, paths, [](Host& h, int bar) {
        if (bar == 1) h.send("own", Host::order(no::Transact{-2}, Trail{4, std::nullopt}));
    }, "own nothing, holds 0"},
    // A close of all takes what is there at its turn, a close of one entry only as many units as it
    // has had at the call.
    {"the host opens, then the script closes all", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::order(no::Transact{2})); h.strategy_close_all(); }
    }, "1 a 0/3@110, 2 own 0/2@120, 2 close 5/0@120, holds 0, 3 a 110>120 close 2=30, 2 own 120>120 close 2=0"},
    {"the script closes all, then the host opens at once", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.strategy_close_all(); h.send("own", Host::order(no::Transact{2})); h.at_once("own"); }
    }, "1 a 0/3@110, 1 own 0/2@110, 2 close 5/0@120, holds 0, 3 a 110>120 close 2=30, 2 own 110>120 close 2=20"},
    {"the host opens, then the script closes its entry", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::order(no::Transact{2})); h.strategy_close("a"); }
    }, "1 a 0/3@110, 2 own 0/2@120, 2 close 3/0@120, holds 2, 3 a 110>120 close 2=30"},
    // The script is flat as it calls. At its turn it closes those two units and opens its own.
    {"the host opens, then the script turns", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) { h.send("own", Host::order(no::Transact{2})); h.enter("t", -1); }
    }, "1 own 0/2@110, 1 t 2/-1@110, holds -1, 2 own 110>110 t 1=0"},
    // All lots have gone again by the time the script's side hears of the last one's opening. Of a list that
    // has held three lots the address checks see a read ahead of its first place, of a shorter one not always.
    {"the host opens at once, and its next order closes that", trades_on_close, paths, [](Host& h, int bar) {
        if (bar == 1) for (const char* early : {"one", "two"}) h.send(early, Host::order(no::Transact{1}));
        if (bar == 2) { h.send("all", Host::flatten()); h.send("own", Host::order(no::Transact{2})); h.at_once("own"); }
    }, "1 one 0/1@108, 1 two 0/1@108, 2 own 0/2@118, 2 all 4/0@118, holds 0, 1 one 108>118 all 2=10, "
       "1 two 108>118 all 2=10, 2 own 118>118 all 2=0"},

    // Beside a lot below zero the position says how much an order closes. The order goes through the
    // lots of the other side, the oldest first, and such a lot gives it units back. That version
    // opened no such lot.
    {"a sale of more than the position beside a lot below zero, then all", any, steps, [](Host& h, int bar) {
        below_zero(h, bar);
        if (bar == 3) h.send("sale", Host::order(no::Transact{-8}));
        // Lots of 4 and -7 are left, 3 short. To close that it buys, and no lot is on the other side.
        if (bar == 4) h.send("all", Host::flatten());
    }, lots_3_9_and_7_below + "4 sale 8/0@140, 5 all 0/3@150, holds 0, 3 a 110>140 sale 4=90, "
       "5 own 120>140 sale 4=100"},
    {"the same, the oldest first", fifo, steps, [](Host& h, int bar) {
        below_zero(h, bar);
        if (bar == 3) h.send("sale", Host::order(no::Transact{-8}));
        if (bar == 4) h.send("all", Host::flatten());
    }, lots_3_9_and_7_below + "4 sale 8/0@140, 5 all 0/3@150, holds 0, 3 a 110>140 sale 4=90, "
       "5 own 120>140 sale 4=100"},
    {"all beside a lot below zero", fifo, steps, [](Host& h, int bar) {
        below_zero(h, bar);
        if (bar == 3) h.send("all", Host::flatten());
    }, lots_3_9_and_7_below + "4 all 5/0@140, holds 0, 3 a 110>140 all 4=90, 2 own 120>140 all 4=40"},
    {"one lot beside a lot below zero", fifo, steps, [](Host& h, int bar) {
        below_zero(h, bar);
        if (bar == 3) h.send("one", h.of_lot("own", Host::reduce(9)));
    }, lots_3_9_and_7_below + "4 one 5/0@140, holds 0, 5 own 120>140 one 4=100"},
    {"a turn to 2 short beside a lot below zero", fifo, steps, [](Host& h, int bar) {
        below_zero(h, bar);
        if (bar == 3) h.send("turn", Host::order(no::ReverseTo{-2}));
    }, lots_3_9_and_7_below + "4 turn 7/0@140, holds -2, 3 a 110>140 turn 4=90, 4 own 120>140 turn 4=80"},
    // As everywhere a turn needs a position of the other side. Here 7 and -7 add up to none.
    {"a turn to 2 short where the lots add up to zero", fifo, steps, [](Host& h, int bar) {
        below_zero(h, bar);
        if (bar == 3) h.send("all", Host::flatten());
        if (bar == 4) h.send("turn", Host::order(no::ReverseTo{-2}));
    }, lots_3_9_and_7_below + "4 all 5/0@140, turn refused, holds 0, 3 a 110>140 all 4=90, 2 own 120>140 all 4=40"},
    // And here 4 and -7 are 3 short already.
    {"a turn to 2 short where the lots are 3 short", fifo, steps, [](Host& h, int bar) {
        below_zero(h, bar);
        if (bar == 3) h.send("sale", Host::order(no::Transact{-8}));
        if (bar == 4) h.send("turn", Host::order(no::ReverseTo{-2}));
    }, lots_3_9_and_7_below + "4 sale 8/0@140, turn refused, holds -3, 3 a 110>140 sale 4=90, "
       "5 own 120>140 sale 4=100"},
    // The script itself has sold the twelve. Behind an order of the host `b` would have its one unit again.
    {"a sale where only a lot below zero is held", fifo, steps, [](Host& h, int bar) {
        h.set_pine_risk_max_position_size(5);
        for (const char* id : {"own", "all"}) h.names.insert(id);
        if (bar == 0) h.strategy_order("own", true, 12);
        if (bar == 1) { h.enter("b", 1, none, 140); h.strategy_order("all", false, 12); }
        if (bar == 4) h.send("sale", Host::order(no::Transact{-1}));
    }, "1 own 0/12@110, 2 all 12/0@120, 4 b 0/-7@140, 5 sale -7/-8@150, holds -8, 12 own 110>120 all 2=120, "
       "-7 b 140>150 sale 5=-70"},
    // It waits for the lot of -7. The position is long, so there is nothing to close on that side.
    {"an order behind the entry that opens below zero", fifo, steps, [](Host& h, int bar) {
        below_zero(h, bar);
        if (bar == 2) h.send("own2", h.after("b", Host::reduce(2)));
    }, lots_3_9_and_7_below + "own2 cancelled, holds 5"},
    // At its call the position is 5 long. At the trail's first price the sale has made it 3 short. So the
    // trail buys, and its stop stands above that price.
    {"a trail for the lot below zero, sent before the position turns", fifo, steps, [](Host& h, int bar) {
        below_zero(h, bar);
        if (bar == 3) {
            h.send("sale", Host::order(no::Transact{-8}));
            h.send("trail", h.of_lot("b", Host::flatten(Trail{2, std::nullopt})));
        }
        if (bar == 4) h.note("stop at ", h.trail_state(h.sent["trail"]).value().current_level);
    }, lots_3_9_and_7_below + "4 sale 8/0@140, stop at 142, 5 trail 0/3@150, holds 0, 3 a 110>140 sale 4=90, "
       "5 own 120>140 sale 4=100"},
    // The exit ends the lot of -7 in the book of the orders. The list of the trades gives its units to the
    // oldest lot, so it has 19 and -7 there. The sale leaves 2 short in the one and 5 and -7 in the other.
    // To close that by the name of the second lot it buys 2, and in the list that opens a lot.
    {"a close by name where the two books have other lots", fifo, steps, [](Host& h, int bar) {
        h.set_pine_risk_max_position_size(5);
        if (bar == 0) h.send("own", Host::order(no::Transact{12}));
        if (bar == 1) h.enter("b", 1);
        if (bar == 2) h.leave("x", "b", 100, none);
        if (bar == 3) h.send("sale", Host::order(no::Transact{-14}));
        if (bar == 4) h.send("one", h.of_lot("b", Host::flatten()));
    }, "1 own 0/12@110, 2 b 0/-7@120, 3 x -7/0@130, 4 sale 14/0@140, 5 one 0/2@150, holds 0, "
       "-7 own 110>130 x 3=-140, 14 own 110>140 sale 4=420"},

    // By name the script reaches none of them. The lot goes by the number of its request, and a text
    // with the same digits is another name.
    {"a close of the script by the number of the host's lot", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.send("own", Host::order(no::Transact{2}));
        if (bar == 1) h.strategy_close(std::to_string(h.opened["own"].incarnation));
    }, "1 own 0/2@110, holds 2"},
    // With nothing held and no entry of the script that waits, an exit is nothing. An order of the host that
    // still waits is no such entry, also for an exit without a name. So `a` keeps its units, as in the script alone.
    {"an exit without a name where only the host's order waits", fifo, steps, [](Host& h, int bar) {
        if (bar != 0) return;
        h.send("far", Host::order(no::Transact{1}, Limit{50}));
        h.leave("x", "", 115, none);
        h.enter("a", 3);
    }, "1 a 0/3@110, holds 3"},
    {"the same behind an entry that is cancelled", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) { h.send("far", Host::order(no::Transact{1}, Limit{50})); h.enter("a", 3, 90); }
        if (bar == 1) { h.strategy_cancel("a"); h.leave("x", "", 115, none); h.enter("b", 3); }
    }, "2 b 0/3@120, holds 3"},
    // Once the host's order has opened a lot, the exit covers that.
    {"an exit without a name for the host's lot alone", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.send("own", Host::order(no::Transact{2}));
        if (bar == 1) h.leave("x", "", 125, none);
    }, "1 own 0/2@110, 3 x 2/0@130, holds 0, 2 own 110>130 x 3=40"},
    // Five entries on one side are all that this script may have. Those that are held count at its call. Those that
    // still wait there do not, but behind each that trades ahead of the entry's turn the call is made again.
    {"the host's openings count for the limit on entries", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) for (int i = 0; i < 5; ++i) h.send("own", Host::order(no::Transact{1}));
        if (bar == 1) h.enter("a", 1);
    }, "1 own 0/1@110, 1 own 0/1@110, 1 own 0/1@110, 1 own 0/1@110, 1 own 0/1@110, holds 5"},
    {"so do the host's openings that trade ahead of the entry's turn", fifo, steps, [](Host& h, int bar) {
        if (bar != 0) return;
        for (int i = 0; i < 5; ++i) h.send("own", Host::order(no::Transact{1}));
        h.enter("a", 1);
    }, "1 own 0/1@110, 1 own 0/1@110, 1 own 0/1@110, 1 own 0/1@110, 1 own 0/1@110, holds 5"},
    {"the host's openings that still wait behind the entry's turn don't", fifo, steps, [](Host& h, int bar) {
        if (bar != 0) return;
        for (int i = 0; i < 5; ++i) h.send("own", Host::order(no::Transact{1}, Limit{50}));
        h.enter("a", 1);
    }, "1 a 0/1@110, holds 1"},
    // Bar 2 ends the one day that this script may lose. From then on its calls get no units. The host's do.
    {"the host opens behind a limit that stops the script", each_day, steps, [](Host& h, int bar) {
        h.set_pine_risk_max_cons_loss_days(1);
        if (bar == 0) h.enter("a", -3);
        if (bar == 3) { h.enter("b", 2); h.send("own", Host::order(no::Transact{1})); }
    }, "1 a 0/-3@110, 3 close 3/0@130, 4 own 0/1@140, holds 1, -3 a 110>130 close 3=-60"},
    // "What a host sends trades on behind them, whether it opens or closes" (docs/order-machine.md, rule 22). So the
    // host's lot has its stop and its target there, sent behind it or with it, and moved or not.
    {"the host's stop behind that limit", each_day, falls, [](Host& h, int bar) {
        host_buys_behind_a_limit(h, bar);
        if (bar == 4) h.send("stop", Host::reduce(1, Stop{94}));
    }, buys_behind_a_limit + "5 stop 1/0@94, holds 0, -3 a 110>115 close 3=-15, 1 own 95>94 stop 5=-1"},
    {"the host's target behind it", each_day, falls, [](Host& h, int bar) {
        host_buys_behind_a_limit(h, bar);
        if (bar == 4) h.send("target", Host::reduce(1, Limit{96}));
    }, buys_behind_a_limit + "5 target 1/0@96, holds 0, -3 a 110>115 close 3=-15, 1 own 95>96 target 5=1"},
    {"the stop sent with the host's entry behind it", each_day, falls, [](Host& h, int bar) {
        host_buys_behind_a_limit(h, bar);
        if (bar == 3) h.send("stop", h.after("own", Host::reduce(1, Stop{94})));
    }, buys_behind_a_limit + "4 stop 1/0@94, holds 0, -3 a 110>115 close 3=-15, 1 own 95>94 stop 4=-1"},
    {"that stop moved once", each_day, falls, [](Host& h, int bar) {
        host_buys_behind_a_limit(h, bar);
        if (bar == 3) h.send("stop", h.after("own", Host::reduce(1, Stop{80})));
        if (bar == 4) h.resend("stop", Host::reduce(1, Stop{94}));
    }, buys_behind_a_limit + "5 stop 1/0@94, holds 0, -3 a 110>115 close 3=-15, 1 own 95>94 stop 5=-1"},
    // An order that the script sent before that opens a lot behind it. The stop for that is the first order that the
    // host sends in this run.
    {"the host's first order is a stop for a lot of the script", each_day, falls, [](Host& h, int bar) {
        h.set_pine_risk_max_cons_loss_days(1);
        if (bar == 0) { h.enter("a", -3); h.names.insert("w"); h.strategy_order("w", true, 1, 92); }
        if (bar == 3) h.send("stop", Host::reduce(1, Stop{94}));
    }, "1 a 0/-3@110, 3 close 3/0@115, 3 w 0/1@92, 4 stop 1/0@94, holds 0, -3 a 110>115 close 3=-15, "
       "1 w 92>94 stop 4=2"},
    // The limit's close takes all that is held, the host's lot too, and the stop of that lot ends with it.
    {"the host's stop for a lot that the limit closes", each_day, falls, [](Host& h, int bar) {
        h.set_pine_risk_max_cons_loss_days(1);
        if (bar == 0) h.enter("a", -3);
        if (bar == 1) h.send("own", Host::order(no::Transact{-1}));
        if (bar == 2) h.send("stop", Host::reduce(1, Stop{125}));
    }, "1 a 0/-3@110, 2 own 0/-1@120, 3 close 4/0@115, stop gone, holds 0, -3 a 110>115 close 3=-15, "
       "-1 own 120>115 close 3=5"},

    // An entry behind a close of the script opens its units, as it was called, also where the host has
    // closed all in between. 1.16.0 answered that in two ways: the entry opened without that close
    // beside it, and with it under the rule "any", and only here it was gone.
    {"a close and an entry of the script, then all at once", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.strategy_close("a"); h.enter("t", -2); h.send("own", Host::flatten()); h.at_once("own"); }
    }, "1 a 0/3@110, 1 own 3/0@110, 2 t 0/-2@120, holds -2, 3 a 110>110 own 1=0"},

    // Two orders of one batch have their turn together, ahead of the script's between them.
    {"two orders of one batch around a turn of the script", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar != 1) return;
        auto one = Host::reduce(1), two = Host::reduce(1);
        one.batch = two.batch = 7;
        h.send("one", one);
        h.enter("t", -2);
        h.send("two", two);
    }, "1 a 0/3@110, 2 one 1/0@120, 2 two 1/0@120, 2 t 1/-2@120, holds -2, 1 a 110>120 one 2=10, "
       "1 a 110>120 two 2=10, 1 a 110>120 t 2=10"},
    // The host hears of a batch behind its last order. Then `two` has traded, so it can't be sent anew, and one
    // more with their number has its turn at the next opening.
    {"the host sends the second of a batch anew as it hears of the first", fifo, steps, batch_of_two,
     "1 a 0/-3@110, 2 one 3/0@120, two not replaced, 2 two 0/-2@120, holds -2, -3 a 110>120 one 2=-30",
     [](Host& h, const std::string& filled) {
        no::ReplaceOptions same_number;
        same_number.keep_handle = true;
        if (filled == "one") h.resend("two", Host::flatten(), same_number);
    }},
    {"the host sends one more of a batch as it hears of the first", fifo, steps, batch_of_two,
     "1 a 0/-3@110, 2 one 3/0@120, 2 two 0/-2@120, 3 more 1/0@130, holds -1, -3 a 110>120 one 2=-30, "
     "-1 two 120>130 more 3=-10",
     [](Host& h, const std::string& filled) {
        auto more = Host::order(no::Transact{1});
        more.batch = 7;
        if (filled == "one") h.send("more", more);
    }},
    // The first of this batch takes both lots that the last one is for, so that one ends there. The group of the second
    // reaches it all the same: its turn was still to come.
    {"a group reaches an order for two lots that are gone", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 1); h.enter("b", 2); }
        if (bar != 1) return;
        auto all = Host::flatten(), sale = Host::in_group(Host::order(no::Transact{-1}), 1),
             lots = Host::in_group(Host::flatten(), 2);
        const auto one = std::get<no::BindOpening>(h.of_lot("a", all).owner);
        no::BindOpenings both;
        both.openings = {one.opening, h.opened["b"]};
        both.cycle = one.cycle;
        lots.owner = both;
        all.batch = sale.batch = lots.batch = 7;
        h.send("all", all);
        h.send("sale", sale);
        h.send("lots", lots);
    }, "1 a 0/1@110, 1 b 0/2@110, 2 all 3/0@120, 2 sale 0/-1@120, lots gone, holds -1, 1 a 110>120 all 2=10, "
       "2 b 110>120 all 2=20"},
    // The account's order has its turn between the two, or ahead of them. The host hears of all three behind the
    // last one. By then it can't send any of them anew. Behind `one` the account's close takes what is left.
    {"the account closes in the middle of the host's batch", each_day, steps, [](Host& h, int bar) {
        batch_behind_a_lost_day(h, bar, Host::order(no::Transact{1}), Host::order(no::Transact{1}, Stop{125}));
    }, "1 a 0/-3@110, 3 one 1/0@130, two not replaced, 3 close 2/0@130, 3 two 0/1@130, holds 1, "
       "-1 a 110>130 one 3=-20, -2 a 110>130 close 3=-40",
     [](Host& h, const std::string& filled) {
        if (filled == "one") h.resend("two", Host::flatten(), {false, true});
    }},
    {"the account closes ahead of the host's batch", each_day, steps, [](Host& h, int bar) {
        batch_behind_a_lost_day(h, bar, Host::order(no::Transact{-1}), Host::order(no::Transact{-1}));
    }, "1 a 0/-3@110, 3 close 3/0@130, one not replaced, 3 one 0/-1@130, 3 two 0/-1@130, holds -2, "
       "-3 a 110>130 close 3=-60",
     [](Host& h, const std::string& filled) {
        if (!h.names.count(filled)) h.resend("one", Host::flatten(), {false, true}); // it is the account's
    }},
    // The account's close has its turn with the newest batch that waits, and here that is an order of the host far away.
    // It has no turn at this price, so the host hears of the close before the script's next order trades, as without it.
    {"the host reads the position as the account closes", each_day, falls, [](Host& h, int bar) {
        h.set_pine_risk_max_cons_loss_days(1);
        const auto far = Host::order(no::Transact{1}, Limit{50.0 - bar});
        if (bar == 0) { h.enter("a", -3); h.send("far", far); }
        if (bar == 2) { h.names.insert("b"); h.strategy_order("b", true, 2, 116); h.resend("far", far); }
    }, "1 a 0/-3@110, reads -3, 3 close 3/0@115, reads 0, 3 b 0/2@115, reads 2, holds 2, -3 a 110>115 close 3=-15",
     [](Host& h, const std::string&) { h.note("reads ", h.physical_position().signed_units); }},
    // A target of the host for what is held: this price hasn't reached it either. A close "meets its lots at its first
    // turn" (docs/pages/native-engine.md, "Native requests"), and that was on the bar before. So it ends with the 3.
    {"the same beside a target of the host", each_day, falls, [](Host& h, int bar) {
        h.set_pine_risk_max_cons_loss_days(1);
        if (bar == 0) h.enter("a", -3);
        if (bar == 1) h.send("far", Host::reduce(1, Limit{50}));
        if (bar == 2) { h.names.insert("b"); h.strategy_order("b", true, 2, 116); }
    }, "1 a 0/-3@110, reads -3, 3 close 3/0@115, reads 0, 3 b 0/2@115, reads 2, far gone, holds 2, "
       "-3 a 110>115 close 3=-15",
     [](Host& h, const std::string&) { h.note("reads ", h.physical_position().signed_units); }},
    // "A replace is a new call", and its place is "behind the orders sent before it" (the same section). The host
    // replaces the target behind the call of b. At its turn the account has closed the 3 and b holds 2, so the target
    // sells one of these. For them 115 is beyond 49.
    {"the same with that target replaced", each_day, falls, [](Host& h, int bar) {
        h.set_pine_risk_max_cons_loss_days(1);
        if (bar == 0) h.enter("a", -3);
        if (bar == 1) h.send("far", Host::reduce(1, Limit{50}));
        if (bar == 2) {
            h.names.insert("b");
            h.strategy_order("b", true, 2, 116);
            h.resend("far", Host::reduce(1, Limit{49}));
        }
    }, "1 a 0/-3@110, reads -3, 3 close 3/0@115, reads 0, 3 b 0/2@115, reads 2, 3 far 1/0@115, reads 1, holds 1, "
       "-3 a 110>115 close 3=-15, 1 b 115>115 far 3=0",
     [](Host& h, const std::string&) { h.note("reads ", h.physical_position().signed_units); }},
    // A margin call is one of the script's orders. The script sells 8,333 at the close and gets 119 for them. Against
    // 120 that leaves 991,667 for a value of 999,960. What is missing is worth 69 units, and the call buys four times
    // as many at the next opening. The host has sent its two as it heard of that sale, so both go ahead of the call:
    // "a host's order that was sent before goes ahead of it" (docs/order-machine.md, rule 13).
    {"a margin call behind the host's batch", slips_on_close, falls, [](Host& h, int bar) {
        if (bar != 2) return;
        h.send("far", Host::order(no::Transact{1}, Limit{50}));
        h.enter("a", -8333);
    }, "2 a 0/-8333@119, 3 one 1/0@116, two not replaced, 3 two 1/0@116, 3 close 276/0@116, holds -8055, "
       "-1 a 119>116 one 3=3, -1 a 119>116 two 3=3, -276 a 119>116 close 3=828",
     [](Host& h, const std::string& filled) {
        if (filled == "a") {
            auto one = Host::reduce(1), two = Host::reduce(1, Stop{110});
            one.batch = two.batch = 7;
            h.send("one", one);
            h.send("two", two);
        }
        if (filled == "one") h.resend("two", Host::flatten(), {false, true});
    }},
    // What the script sends behind a waiting call trades with it, and an order of the host that no price reaches
    // changes nothing of that.
    {"an exit of the script behind a waiting margin call", after_fills, steps, exit_behind_a_call,
     sells_what_it_was_sized_for},
    {"the same beside an order of the host far away", after_fills, steps, [](Host& h, int bar) {
        if (bar == 0) h.send("far", Host::order(no::Transact{1}, Limit{50}));
        exit_behind_a_call(h, bar);
    }, sells_what_it_was_sized_for},
    // The two prices of an exit are one call.
    {"the host cancels one price of an exit", fifo, waves, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar != 1) return;
        h.leave("x", "a", 133, 100);
        h.list();
        h.cancel(h.native_working_requests().front().definition->handle);
        h.list();
    }, "1 a 0/3@110, lists x x, lists nothing, holds 3"},

    // An entry on the way down trades at 106 itself, and no longer half a tick before it. So a stop
    // at 106 that doesn't see that price has the low, a price that is reached there is 106, and a
    // trail follows from there.
    {"a stop at that price when it hears of it", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 106); h.send("own", h.behind("a", Host::reduce(2, Stop{106}))); }
    }, "1 a 0/3@106, 1 own 2/0@104, holds 1, 2 a 106>104 own 1=-4"},
    {"a stop above that price", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 106); h.send("own", h.after("a", Host::reduce(2, Stop{107}))); }
    }, "1 a 0/3@106, 1 own 2/0@106, holds 1, 2 a 106>106 own 1=0"},
    {"a limit below that price", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 106); h.send("own", h.after("a", Host::reduce(2, Limit{105}))); }
    }, "1 a 0/3@106, 1 own 2/0@106, holds 1, 2 a 106>106 own 1=0"},
    {"a trail from that price on", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 106); h.send("own", h.after("a", Host::reduce(2, Trail{1, std::nullopt}))); }
    }, "1 a 0/3@106, 1 own 2/0@105, holds 1, 2 a 106>105 own 1=-2"},
    // The script trades as it does alone, its purchase ahead of its sale (docs/order-machine.md, rule 13), so the lot
    // that the trail waits for never opens.
    {"a trail without a distance, then the script's stop at that price", fifo, paths, [](Host& h, int bar) {
        if (bar != 0) return;
        h.enter("a", -2, 111);
        h.send("own", h.after("a", Host::reduce(1, Trail{0, std::nullopt})));
        h.names.insert("c");
        h.strategy_order("c", true, 2, none, 111);
    }, "1 c 0/2@111, 1 a 2/0@111, own cancelled, holds 0, 2 c 111>111 a 1=0"},
    // Sent on the way, such a trail trades there at once, and the stop behind it gets no lot. It was the same in that
    // version, but the trail bought at 110.5.
    {"a trail without a distance, then a stop, both on the way", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3, 111);
    }, "1 a 0/-3@111, 1 one 3/0@111, two nothing, holds 0, -3 a 111>111 one 1=0",
     [](Host& h, const std::string& filled) {
        if (filled != "a") return;
        h.send("one", Host::flatten(Trail{0, std::nullopt}));
        h.send("two", Host::reduce(1, Stop{125}));
    }},
    // This entry pays 107 where the way comes to 106. "The trail of a child counts the limit's own price first all the
    // same" (docs/pages/native-engine.md, "Selected exposure and current execution"). A program of that version sold at
    // 105, too, and one beside a script at 105.5.
    {"a trail behind a limit that needs a tick more", a_tick_more, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 107); h.send("own", h.after("a", Host::reduce(1, Trail{2, std::nullopt}))); }
    }, "1 a 0/3@107, 1 own 1/0@105, holds 2, 1 a 107>105 own 1=-2"},
    {"the same behind a limit of the host", a_tick_more, paths, [](Host& h, int bar) {
        if (bar != 0) return;
        h.send("in", Host::order(no::Transact{1}, Limit{107}));
        h.send("own", h.after("in", Host::reduce(1, Trail{2, std::nullopt})));
    }, "1 in 0/1@107, 1 own 1/0@105, holds 0, 1 in 107>105 own 1=-2"},
    // "In a run fed by prints it starts with the print, also where that has jumped over the limit of its entry" (the guide,
    // "Anchored legs as bracket children"). So it counts the 115 at which the limit trades, and not the 120 of the call.
    {"the same where a trade jumps over that limit", trades, falls, [](Host& h, int bar) {
        if (bar != 2) return;
        h.send("in", Host::order(no::Transact{1}, Limit{116}));
        h.send("own", h.after("in", Host::reduce(1, Trail{3, std::nullopt})));
    }, "3 in 0/1@115, 3 own 1/0@90, holds 0, 1 in 115>90 own 3=-25"},
    // On bars a price counts for the lots that are held when it is shown, as in a native program (the guide,
    // "Cohorts"). A lot that comes and goes at one opening or corner leaves nothing with the trail, and one that comes
    // exactly at the close counts the next opening, also while an exit of the script waits. One that was held before
    // counts the opening at which it goes.
    {"the trail of a cohort whose lot comes and goes at one opening", fifo, up_to_110, [](Host& h, int bar) {
        cohort_with_a_trail(h, bar);
        if (bar == 2) { h.buy_for_cohort("two"); h.send("out", h.of_cohort()); }
        if (bar == 3) h.buy_for_cohort("three");
    }, "1 one 0/1@100, 2 all 1/0@102, 3 two 0/1@110, 3 out 1/0@110, 4 three 0/1@107, holds 1, "
       "1 one 100>102 all 2=2, 1 two 110>110 out 3=0"},
    {"the trail of a cohort whose lot comes and goes at one corner", fifo, turns_at_110, [](Host& h, int bar) {
        cohort_with_a_trail(h, bar);
        if (bar == 2) { h.buy_for_cohort("two", Stop{110}); h.send("out", h.of_cohort(Limit{110})); }
        if (bar == 3) h.buy_for_cohort("three");
    }, "1 one 0/1@100, 2 all 1/0@102, 3 two 0/1@110, 3 out 1/0@110, 4 three 0/1@107, holds 1, "
       "1 one 100>102 all 2=2, 1 two 110>110 out 3=0"},
    // One that stays there counts the corner, and one that goes at the next halt of the way counts that halt.
    {"the trail of a cohort whose lot comes at a corner and stays", fifo, turns_at_110, [](Host& h, int bar) {
        cohort_with_a_trail(h, bar);
        if (bar == 2) h.buy_for_cohort("two", Stop{110});
    }, "1 one 0/1@100, 2 all 1/0@102, 3 two 0/1@110, 3 trail 1/0@106, holds 0, 1 one 100>102 all 2=2, "
       "1 two 110>106 trail 3=-4"},
    {"the trail of a cohort whose lot comes on the way and goes at a halt", fifo, down_to_103, [](Host& h, int bar) {
        cohort_with_a_trail(h, bar);
        if (bar == 2) { h.buy_for_cohort("two", Stop{104}); h.send("out", h.of_cohort(Limit{108})); }
        if (bar == 3) h.buy_for_cohort("three");
    }, "1 one 0/1@100, 2 all 1/0@102, 3 two 0/1@104, 3 out 1/0@108, 4 three 0/1@105, 5 trail 1/0@103, holds 0, "
       "1 one 100>102 all 2=2, 1 two 104>108 out 3=4, 1 three 105>103 trail 5=-2"},
    {"the trail of a cohort whose lot comes at a close", fifo, closes_at_110, [](Host& h, int bar) {
        cohort_with_a_trail(h, bar);
        if (bar == 0) h.enter("a", 1);
        if (bar == 1) h.leave("x", "a", 500, none); // it only waits
        if (bar == 2) h.buy_for_cohort("two", no::StopLimit{114, 110});
    }, "1 one 0/1@100, 1 a 0/1@100, 2 all 1/0@102, 3 two 0/1@110, holds 2, 1 one 100>102 all 2=2"},
    // The chart opens at 110 and its first smaller bar at 104. The next stretch begins at 104, so that is the first
    // price that the lot of 110 counts, and it stays.
    {"the trail of a cohort whose lot comes where the chart opens by itself", smaller_bars, down_from_an_opening_of_its_own,
     [](Host& h, int bar) {
        cohort_with_a_trail(h, bar);
        if (bar == 2) h.buy_for_cohort("two");
    }, "1 one 0/1@100, 2 all 1/0@102, 3 two 0/1@110, holds 1, 1 one 100>102 all 2=2", {}, {100, 100, 102, 110, 104}},
    {"the trail of a cohort whose lot an older target takes at an opening", fifo, up_to_110, older_target, lot_sold_at_105},
    {"the trail of a cohort whose lot an older target takes at a trade", trades, up_to_110, older_target, lot_sold_at_105},
    // One sale turns the lot at the opening of 107, and the target takes the new one there. So 107 doesn't count for that
    // one, and 110 is still the trail's best price.
    {"the trail of a cohort whose lot one order turns", fifo, up_to_110, [](Host& h, int bar) {
        if (bar == 0) { h.buy_for_cohort("one"); h.send("trail", h.of_cohort(Trail{4, std::nullopt})); }
        if (bar == 3) {
            h.for_cohort("down", Host::order(no::Transact{-2}));
            h.send("out", h.of_cohort(Limit{120}));
        }
        if (bar == 4) h.buy_for_cohort("three");
    }, "1 one 0/1@100, 4 down 1/-1@107, 4 out 1/0@107, 5 three 0/1@105, 5 trail 1/0@105, holds 0, "
       "1 one 100>107 down 4=7, -1 down 107>107 out 4=0, 1 three 105>105 trail 5=0"},
    // "It looks, too, where the way of a bar ... comes to the start of a trail for the first time" (the guide, "The rules of
    // a run", `looks_after_each_lot`), and every running trail sees that price then. The second trail starts at 107, where
    // the lot opens on the way down. So the first one, which had 102 for its best price, sells at 103.
    {"the trail of a cohort whose lot comes where another trail starts", fifo, down_from_110, [](Host& h, int bar) {
        cohort_with_a_trail(h, bar);
        if (bar == 2) { h.send("far", h.of_cohort(Trail{20, 107.0})); h.buy_for_cohort("two", Limit{107}); }
    }, "1 one 0/1@100, 2 all 1/0@102, 3 two 0/1@107, 3 trail 1/0@103, holds 0, 1 one 100>102 all 2=2, "
       "1 two 107>103 trail 3=-4"},
    // So it is with the start of one that runs already: this one has begun at the opening of 110, beyond its start.
    {"the trail of a cohort and the start of one that runs already", fifo, down_from_110, [](Host& h, int bar) {
        cohort_with_a_trail(h, bar);
        if (bar != 2) return;
        h.send("far", Host::order(no::Transact{-1}, Trail{20, 107.0}));
        h.buy_for_cohort("two", Limit{108});
    }, "1 one 0/1@100, 2 all 1/0@102, 3 two 0/1@108, 3 trail 1/0@103, holds 0, 1 one 100>102 all 2=2, "
       "1 two 108>103 trail 3=-5"},
    // "A turn that only starts a trail ... is a turn like any other" (the guide), and this one was sent before the target at
    // that price. So it has started as the lot goes, and the lot of 105 goes at 107 - 4.
    {"the trail of a cohort that starts where a younger target takes its lot", fifo, up_then_103, [](Host& h, int bar) {
        if (bar == 0) {
            h.buy_for_cohort("one");
            h.send("trail", h.of_cohort(Trail{4, 107.0}));
            h.send("out", h.of_cohort(Limit{107}));
        }
        if (bar == 2) h.buy_for_cohort("two");
    }, "1 one 0/1@100, 2 out 1/0@107, 3 two 0/1@105, 4 trail 1/0@103, holds 0, 1 one 100>107 out 2=7, "
       "1 two 105>103 trail 4=-2"},
    // At 115 the 8,000 need 920,000 and have 880,000. What is missing is worth 347 units, and the account buys four times
    // as many there. At 130 the 6,612 need 859,560 and have 780,820: four times 605.
    {"the account looks where a trail of the host starts", fifo, up_to_130, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -8000);
        if (bar == 1) h.send("far", Host::order(no::Transact{-1}, Trail{20, 115.0}));
    }, "1 a 0/-8000@100, 2 close 1388/0@115, 2 close 2420/0@130, holds -4192, -1388 a 100>115 close 2=-20820, "
       "-2420 a 100>130 close 2=-72600"},
    // The same bars as single trades, and the one at 130 comes straight from 100. So the call from 115 trades at 130. The
    // 6,612 need 859,560 there and have 760,000. The account buys four times 765 at the next trade.
    {"the account looks where a trade comes past the start of a trail of the host", trades, up_to_130,
     [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -8000);
        if (bar == 1) h.send("far", Host::order(no::Transact{-1}, Trail{20, 115.0}));
    }, "1 a 0/-8000@100, 2 close 1388/0@130, 2 close 3060/0@130, holds -3552, -1388 a 100>130 close 2=-41640, "
       "-3060 a 100>130 close 2=-91800"},
    // So it is in the round on the close behind a trade. The script sells 8,333 at 120 and gets 119 for them, and the trail
    // behind that sale is at its start there. What is missing is worth 69 units, and the account buys four times as many
    // at once, for 121.
    {"the account looks where a trail of the host starts on the close", slips_on_the_last_trade, falls, [](Host& h, int bar) {
        if (bar != 2) return;
        h.enter("a", -8333);
        h.send("own", h.after("a", Host::reduce(1, Trail{40, 120.0})));
    }, "2 a 0/-8333@119, 2 close 276/0@121, holds -8057, -276 a 119>121 close 2=-552"},
    // The script sells 9,050 on the way down, and at the close of 108 they need 977,400 and have 972,850. What is missing
    // is worth 42 units, and the account buys four times as many. The child was sent before that and waited for its entry,
    // so it goes first: "a host's order that was sent before goes ahead of it" (docs/order-machine.md, rule 13).
    {"a margin call behind a child at market on the close", on_close, up_to_108, [](Host& h, int bar) {
        if (bar != 0) return;
        h.enter("a", -9050, none, 105);
        h.send("own", h.after("a", Host::reduce(100)));
    }, "1 a 0/-9050@105, 1 own 100/0@108, 1 close 168/0@108, holds -8782, -100 a 105>108 own 1=-300, "
       "-168 a 105>108 close 1=-504"},
    // At a single trade every lot counts its price, one that comes there too (the guide, "Cohorts"). The first trail has
    // started exactly at a trade of 102. At 95 it sells the lot, and the stop opens the next one. For that one 95 is the
    // best price of the second trail, so it buys at 100.
    {"the trail of a cohort whose lot an older trail closes at a trade", trades, down_to_95, [](Host& h, int bar) {
        if (bar != 0) return;
        h.buy_for_cohort("one");
        h.send("first", h.of_cohort(Trail{2, 102.0}));
        h.send("trail", h.of_cohort(Trail{4, std::nullopt}));
        h.for_cohort("down", Host::order(no::Transact{-1}, Stop{96}));
    }, "1 one 0/1@100, 2 first 1/0@95, 2 down 0/-1@95, 3 trail 1/0@100, holds 0, 1 one 100>95 first 2=-5, "
       "-1 down 95>100 trail 3=-5"},
    // "In a run fed by prints its first turn is the next print" (the guide, "Selected exposure and current execution"), also
    // if it is a trail that goes on for another one. That one had 121 for its best price and would have sold at the trade
    // of 90, too. The new one keeps the 121 and sells at 100.
    {"a trail that goes on for another one as the host hears of a trade", trades, falls, [](Host& h, int bar) {
        if (bar == 0) h.send("in", Host::order(no::Transact{2}));
        if (bar != 1) return;
        h.send("first", Host::reduce(1, Stop{95}));
        h.send("trail", Host::reduce(1, Trail{20, std::nullopt}));
    }, "1 in 0/2@110, 3 first 1/0@90, 3 trail 1/0@100, holds 0, 1 in 110>90 first 3=-20, 1 in 110>100 trail 3=-10",
     [](Host& h, const std::string& filled) {
        no::ReplaceOptions goes_on;
        goes_on.retain_trigger_state = true;
        if (filled == "first") h.resend("trail", Host::reduce(1, Trail{15, std::nullopt}), goes_on);
    }},
    // A trail without a distance sells at 110 as the way leaves that price. What the host buys there at once has come on
    // the way, so the first price that counts for it is the 101 at the end of that way.
    {"the trail of a cohort whose lot is bought at once where the way leaves", fifo, down_from_110, [](Host& h, int bar) {
        if (bar == 0) { h.send("trail", h.of_cohort(Trail{1, std::nullopt})); h.send("in", Host::order(no::Transact{1})); }
        if (bar == 2) h.send("out", h.of_lot("in", Host::reduce(1, Trail{0, std::nullopt})));
    }, "1 in 0/1@100, 3 out 1/0@110, 3 two 0/1@110, holds 1, 1 in 100>110 out 3=10",
     [](Host& h, const std::string& filled) {
        if (filled == "out") { h.buy_for_cohort("two"); h.at_once("two"); }
    }},
    // A stop of that cohort has met its lot with the purchase, too, so it sells at 105 on the rest of the way.
    {"the stop of a cohort whose lot is bought at once where the way leaves", fifo, down_from_110, [](Host& h, int bar) {
        if (bar == 0) { h.send("stop", h.of_cohort(Stop{105})); h.send("in", Host::order(no::Transact{1})); }
        if (bar == 2) h.send("out", h.of_lot("in", Host::reduce(1, Trail{0, std::nullopt})));
    }, "1 in 0/1@100, 3 out 1/0@110, 3 two 0/1@110, 3 stop 1/0@105, holds 0, 1 in 100>110 out 3=10, "
       "1 two 110>105 stop 3=-5",
     [](Host& h, const std::string& filled) {
        if (filled == "out") { h.buy_for_cohort("two"); h.at_once("two"); }
    }},
    // What the host sends as it hears of such a sale has one look at that price, ahead of the way. So a second trail
    // without a distance sells there, too, and in the next row a stop above that price sells the new lot.
    {"a trail that is sent as another one sells where the way leaves", fifo, down_from_110, [](Host& h, int bar) {
        if (bar == 0) h.send("in", Host::order(no::Transact{2}));
        if (bar == 2) h.send("out", Host::reduce(1, Trail{0, std::nullopt}));
    }, "1 in 0/2@100, 3 out 1/0@110, 3 next 1/0@110, holds 0, 1 in 100>110 out 3=10, 1 in 100>110 next 3=10",
     [](Host& h, const std::string& filled) {
        if (filled == "out") h.send("next", Host::reduce(1, Trail{0, std::nullopt}));
    }},
    // So do two that are sent together where the way halts, as in a program by itself. Red before: the second one waited for
    // what the first would leave, and sold at 101.
    {"two trails that are sent where a stop sells", fifo, down_from_110, [](Host& h, int bar) {
        if (bar == 0) h.send("in", Host::order(no::Transact{3}));
        if (bar == 2) h.send("out", Host::reduce(1, Stop{105}));
    }, "1 in 0/3@100, 3 out 1/0@105, 3 one 1/0@105, 3 two 1/0@105, holds 0, 1 in 100>105 out 3=5, "
       "1 in 100>105 one 3=5, 1 in 100>105 two 3=5",
     [](Host& h, const std::string& filled) {
        if (filled != "out") return;
        for (const char* label : {"one", "two"}) h.send(label, Host::reduce(1, Trail{0, std::nullopt}));
    }},
    {"a lot bought at once there, and an order far away", fifo, down_from_110, [](Host& h, int bar) {
        if (bar == 0) { h.send("stop", h.of_cohort(Stop{115})); h.send("in", Host::order(no::Transact{1})); }
        if (bar == 2) h.send("out", h.of_lot("in", Host::reduce(1, Trail{0, std::nullopt})));
    }, "1 in 0/1@100, 3 out 1/0@110, 3 two 0/1@110, 3 stop 1/0@110, holds 0, 1 in 100>110 out 3=10, "
       "1 two 110>110 stop 3=0",
     [](Host& h, const std::string& filled) {
        if (filled != "out") return;
        h.buy_for_cohort("two");
        h.at_once("two");
        h.send("far", Host::order(no::Transact{1}, Limit{50}));
    }},
    // Between two single trades nobody asks a close for its lots. This one is sent behind its entry and has its turn behind
    // it, at the trade of 119.
    {"a close that is sent behind its entry as the host hears of a trade", trades, falls, [](Host& h, int bar) {
        if (bar == 0) h.send("one", Host::order(no::Transact{1}));
        if (bar == 1) h.send("flat", Host::flatten());
    }, "1 one 0/1@110, 2 flat 1/0@120, 2 in 0/2@119, 2 out 2/0@119, holds 0, 1 one 110>120 flat 2=10, "
       "2 in 119>119 out 2=0",
     [](Host& h, const std::string& filled) {
        if (filled != "flat") return;
        h.send("in", Host::order(no::Transact{2}));
        h.send("out", Host::flatten(Stop{200}));
    }},
    // An order at a price that is sent on the way trades where the way comes to that price, and not where it is sent. The
    // look at the start of `far` at 107 changes nothing about that, so the stop at 107 has its turn at 101.
    {"a stop that is sent at its own price, where a trail has its start", fifo, down_from_110, [](Host& h, int bar) {
        if (bar != 2) return;
        h.send("far", Host::order(no::Transact{-1}, Trail{20, 107.0}));
        h.send("in", Host::order(no::Transact{1}, Limit{107}));
    }, "3 in 0/1@107, 3 own 1/0@101, holds 0, 1 in 107>101 own 3=-6",
     [](Host& h, const std::string& filled) { if (filled == "in") h.send("own", Host::reduce(1, Stop{107})); }},
    // The way halts at 105, where the stop of `far` is met and its limit waits. A trail counts the price of a halt whose
    // turn is nothing but that, too, so it goes on from 105 and sells at 101.
    {"the trail of a cohort where a stop ahead of its limit is met", fifo, down_from_110, [](Host& h, int bar) {
        cohort_with_a_trail(h, bar);
        if (bar != 2) return;
        h.buy_for_cohort("two", Limit{108});
        h.send("far", Host::order(no::Transact{-1}, no::StopLimit{105, 112}));
    }, "1 one 0/1@100, 2 all 1/0@102, 3 two 0/1@108, 3 trail 1/0@101, holds 0, 1 one 100>102 all 2=2, "
       "1 two 108>101 trail 3=-7"},
    // "An order at a price that it sends at an opening ... has its first turn where the next stretch begins" (the guide,
    // "Selected exposure and current execution"), also one that waits for an entry of the same opening, and also where the
    // account looks at the start of a trail there. So the older of the two closes both lots, and in the next row the way
    // begins at 116.
    {"a child that is sent at the opening at which its entry trades", fifo, steps, [](Host& h, int bar) {
        if (bar != 0) return;
        h.send("one", Host::order(no::Transact{1}));
        h.send("two", Host::order(no::Transact{1}, Limit{115}));
    }, "1 one 0/1@110, 1 two 0/1@110, 1 all 2/0@110, child gone, holds 0, 1 one 110>110 all 1=0, 1 two 110>110 all 1=0",
     [](Host& h, const std::string& filled) {
        if (filled != "one") return;
        h.send("all", Host::reduce(2, Stop{115}));
        h.send("child", h.after("two", Host::reduce(1, Limit{105})));
    }},
    // One at market trades there, as in a program by itself: its entry has armed it at this very opening.
    {"a child at market that is sent at the opening at which its entry trades", fifo, steps, [](Host& h, int bar) {
        if (bar != 0) return;
        h.send("one", Host::order(no::Transact{1}));
        h.send("two", Host::order(no::Transact{1}));
    }, "1 one 0/1@110, 1 two 0/1@110, 1 child 1/0@110, holds 1, 1 two 110>110 child 1=0",
     [](Host& h, const std::string& filled) { if (filled == "one") h.send("child", h.after("two", Host::reduce(1))); }},
    {"a limit that is sent where the chart opens by itself, at the start of a trail", smaller_bars, on_from_116,
     [](Host& h, int bar) {
        if (bar != 0) return;
        h.enter("a", 2);
        h.send("trail", h.after("a", Host::reduce(1, Trail{3, 114.0})));
    }, "1 a 0/2@114, 1 own 1/0@116, 1 trail 1/0@114, holds 0, 1 a 114>116 own 1=2, 1 a 114>114 trail 1=0",
     [](Host& h, const std::string& filled) { if (filled == "a") h.send("own", Host::reduce(1, Limit{108})); },
     {114, 114}},
    // The stop at 108 is met at 90, and its limit waits. On the way up one sale turns the lot at 94. For the new one the
    // limit is good right there, and it was sent before this way began.
    {"the stop-limit of a cohort whose lot one order turns", fifo, turns_at_94, [](Host& h, int bar) {
        if (bar == 0) h.send("out", h.of_cohort(no::StopLimit{108, 108}));
        if (bar == 1) h.buy_for_cohort("up", Stop{90});
        if (bar == 1) h.for_cohort("down", Host::order(no::Transact{-3}, Limit{94}));
    }, "2 up 0/1@90, 2 down 1/-2@94, 2 out 2/0@94, holds 0, 1 up 90>94 down 2=4, -2 down 94>94 out 2=0"},
    // "At the chart's own close every order has a turn ahead of the closing calculation" (the guide). The last smaller bar
    // ends at 96 and the chart at 92.
    {"a child at market whose entry trades at the chart's own close", smaller_bars, ends_at_96, [](Host& h, int bar) {
        if (bar != 0) return;
        h.send("own", Host::order(no::Transact{1}, Limit{93}));
        h.send("child", h.after("own", Host::reduce(1)));
    }, "1 own 0/1@92, 1 child 1/0@92, holds 0, 1 own 92>92 child 1=0", {}, {100, 94}, {100, 92}},
    {"at market when it hears of a trade where the last smaller bar opens", smaller_bars, ends_at_96,
     [](Host& h, int bar) {
        if (bar == 0) h.send("own", Host::order(no::Transact{1}, Stop{96}));
    }, "1 own 0/1@96, 1 out 1/0@92, holds 0, 1 own 96>92 out 1=-4",
     [](Host& h, const std::string& filled) { if (filled == "own") h.send("out", Host::reduce(1)); },
     {100, 94}, {100, 92}},
    // The way doesn't see a script's stop at exactly 0, so it trades at the end of the fall, as without the
    // host's order that waits (tests/test_order_zero_level.cpp). In that version it never traded.
    {"the script's stop at 0, while a limit of the host waits", fifo, past_zero, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.leave("x", "a", none, 0); h.send("own", Host::reduce(1, Limit{9})); }
    }, "1 a 0/3@4, 2 x 3/0@-4, own gone, holds 0, 3 a 4>-4 x 2=-24"},

    // `a` trades where the way from 104 up to 108 begins, and its child doesn't see that price. So the
    // way has to come to the child's own price (tests/test_host_orders_two_walks.cpp). That version sold
    // at 104.
    {"a child's stop behind an entry where a way begins", after_fills, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("x", 1, 104);
        if (bar != 1 || h.sent.count("own")) return;
        h.enter("a", 3, 105);
        h.send("own", h.behind("a", Host::reduce(1, Stop{106})));
    }, "1 x 0/1@104, 1 a 0/3@104, 1 own 1/0@106, holds 3, 1 a 104>106 own 1=2"},
    // The trade at 120 has fallen short of this limit, and the next one at 121 jumps over it. It pays
    // its own price (the same part of CHANGELOG.md). That version paid 121.
    {"a limit that a later trade jumps over", trades, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Limit{120.6}));
    }, "1 a 0/3@110, 2 own 1/0@120.6, holds 2, 1 a 110>120.6 own 2=10.6"},
    // So does one that the fill at 110 has armed: it has met that price, and 112 jumps over its own.
    {"the limit of a child that the next trade jumps over", trades, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::reduce(1, Limit{111}))); }
    }, "1 a 0/3@110, 1 own 1/0@111, holds 2, 1 a 110>111 own 1=1"},

    // Two of the script's orders with one of the host's between them, all due at one opening. That one parts them:
    // "A host's own order beside a script's stands between them by the time at which each was sent"
    // (docs/order-machine.md, rule 13).
    {"an order of the host that trades between two of the script", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar != 1) return;
        h.names.insert("s");
        h.strategy_order("s", false, 2, none, 125);
        h.send("own", Host::order(no::Transact{1}));
        h.enter("b", 1);
    }, "1 a 0/3@110, 2 s 2/0@120, 2 own 0/1@120, 2 b 0/1@120, holds 3, 2 a 110>120 s 2=20"},
    // So does one that comes there only as its entry trades.
    {"a child of the host that trades ahead of the script's entry", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar != 1) return;
        h.send("own", Host::order(no::Transact{1}));
        h.send("child", h.after("own", Host::reduce(1, Stop{125})));
        h.enter("b", 1);
    }, "1 a 0/3@110, 2 own 0/1@120, 2 child 1/0@120, 2 b 0/1@120, holds 4, 1 own 120>120 child 2=0"},
    // One that waits for an entry of the script isn't among those that the opening finds, so the script's two trade
    // together, as they do alone.
    {"sent between two entries", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::reduce(1))); h.enter("b", 2); }
    }, "1 a 0/3@110, 1 b 0/2@110, 1 own 1/0@110, holds 4, 1 a 110>110 own 1=0"},

    // An order of the host that goes takes nothing back of what the script has sent: "the book stays as the script's
    // calls have left it, and no exit of the script gets a look" (docs/order-machine.md, rule 8).
    {"the host moves a close behind an exit and a close of the script", fifo, steps, [](Host& h, int bar) {
        exit_of_a_half(h, bar);
        close_of_b(h, bar);
        if (bar == 1) { h.send("far", Host::reduce(1, Limit{500})); h.resend("far", Host::reduce(1, Limit{501})); }
    }, closes_b},
    // "Text that matches nothing is not a command" (native_host.hpp).
    {"the host cancels by a text that nobody has", fifo, steps, [](Host& h, int bar) {
        exit_of_a_half(h, bar);
        close_of_b(h, bar);
        if (bar == 1) h.cancel_where("nobody");
    }, closes_b},
    // An order of the script that goes "also gives back the units that an earlier close of the same calculation has
    // taken from the book" (rule 8), whoever cancels it. So this turn has the 3 units ahead of it again and sells 5.
    {"the script cancels an entry between a close and a turn", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.enter("z", 1, 50); }
        if (bar == 1) { h.strategy_close("a"); h.strategy_cancel("z"); h.enter("t", -2); }
    }, "1 a 0/3@110, 2 close 3/0@120, 2 t 0/-5@120, holds -5, 3 a 110>120 close 2=30"},
    {"the host cancels that entry", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.enter("z", 1, 50); }
        if (bar != 1) return;
        const auto z = h.native_working_requests().front().definition->handle;
        h.strategy_close("a");
        h.cancel(z);
        h.enter("t", -2);
    }, "1 a 0/3@110, 2 close 3/0@120, 2 t 0/-5@120, holds -5, 3 a 110>120 close 2=30"},

    // A call that is refused ends nothing, as in that version. The older order trades, and what waits for it, too. But
    // it refused other calls. The account can pay for 9,000 at 108, where the script calls, and not at their own price
    // of 115. So this entry is refused (docs/order-machine.md, rules 5 and 19). That version took it, and at its turn it
    // got nothing.
    {"the script calls the entry again for more than it can pay at 115", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", -3, 115); h.send("own", h.after("a", Host::reduce(2, Limit{110}))); }
        if (bar == 1) { h.enter("a", -9000, 115); h.list(); }
    }, "lists a own, 2 a 0/-3@120, 2 own 2/0@110, holds -1, -2 a 120>110 own 2=20"},
    // A plain order is refused wherever it is too dear. That version sold the million.
    {"the script calls a plain order again for more than it can pay", fifo, paths, [](Host& h, int bar) {
        h.names.insert("a");
        if (bar == 0) { h.strategy_order("a", false, 3, 115); h.send("own", h.after("a", Host::reduce(2, Limit{110}))); }
        if (bar == 1) { h.strategy_order("a", false, 1000000, 115); h.list(); }
    }, "lists a own, 2 a 0/-3@120, 2 own 2/0@110, holds -1, -2 a 120>110 own 2=20"},
    // An entry that is too dear already where the script calls isn't refused: it leaves no order, and the older one goes.
    // That version kept the older one.
    {"the script calls the entry again for more than it can ever pay", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", -3, 115); h.send("own", h.after("a", Host::reduce(2, Limit{110}))); }
        if (bar == 1) { h.enter("a", -1000000, 115); h.list(); }
    }, "lists nothing, own gone, holds 0"},
};

// Two calls of a script that meet at one price, and an order of the host that no price reaches. On every bar the host
// moves it between the two, or cancels it behind them and sends it anew. Or it has a target for what is held, and
// sends that anew between the two. The script trades as it does alone: "One that can't trade at this price stands
// between none" (docs/order-machine.md, rule 13), and "the book stays as the script's calls have left it" (rule 8).
// What it does alone is rule 13, too: a purchase before a sale, an order at market before a stop and a stop before a
// limit.
struct Twice {
    std::string name;
    Setup setup;
    std::function<void(Host&, int)> first, second;
    std::string expected;
};
const std::vector<Twice> twice{
    {"a stop, then an entry", fifo, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.names.insert("s"); h.strategy_order("s", false, 2, none, 125); }
    }, [](Host& h, int bar) { if (bar == 1) h.enter("b", 1); },
     "1 a 0/3@110, 2 b 0/1@120, 2 s 2/0@120, holds 2, 2 a 110>120 s 2=20"},
    // An order that is called again keeps its place among the script's.
    {"a limit called again, then an entry", fifo, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar > 0 && bar < 4) { h.names.insert("s"); h.strategy_order("s", false, 2, 140); }
    }, [](Host& h, int bar) { if (bar == 3) h.enter("b", 1); },
     "1 a 0/3@110, 4 b 0/1@140, 4 s 2/0@140, holds 2, 2 a 110>140 s 4=60"},
    {"an exit called again, then an entry", fifo, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar > 0 && bar < 4) h.leave("x", "a", 140, none);
    }, [](Host& h, int bar) { if (bar == 3) h.enter("b", 1); },
     "1 a 0/3@110, 4 b 0/1@140, 4 x 3/0@140, holds 1, 3 a 110>140 x 4=90"},
    // Under this rule a close is an exit on its lot. A sale ahead of it leaves it the rest.
    {"a close, then an entry, any", any, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.strategy_close("a");
    }, [](Host& h, int bar) { if (bar == 1) h.enter("b", 2); },
     "1 a 0/3@110, 2 b 0/2@120, 2 close 3/0@120, holds 2, 3 a 110>120 close 2=30"},
    {"a sale, then a close, any", any, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.names.insert("s"); h.strategy_order("s", false, 1); }
    }, [](Host& h, int bar) { if (bar == 1) h.strategy_close("a"); },
     "1 a 0/3@110, 2 s 1/0@120, 2 close 2/0@120, holds 0, 1 a 110>120 s 2=10, 2 a 110>120 close 2=20"},
    {"an exit of a half, then a close", fifo, exit_of_a_half, close_of_b, closes_b},
};

int play_twice() {
    enum class Far { None, Moves, Anew, Target };
    std::vector<Scene> all;
    std::deque<std::string> names; // the scenes only point to them
    const auto add = [&](const Twice& row, const char* words, Far far) {
        all.push_back({names.emplace_back(row.name + words).c_str(), row.setup, steps, [&row, far](Host& h, int bar) {
            const auto next = Host::order(no::Transact{1}, Limit{50.0 - bar});
            row.first(h, bar);
            if (far == Far::Moves && bar == 0) h.send("far", next);
            if (far == Far::Moves && bar > 0) h.resend("far", next);
            if (far == Far::Target) {
                if (h.sent.count("far")) h.cancel(h.sent["far"]);
                h.sent.erase("far");
                if (bar > 0 && bar < 5) h.send("far", Host::reduce(1, Limit{500.0 + bar}));
            }
            row.second(h, bar);
            if (far != Far::Anew) return;
            if (bar > 0) h.cancel(h.sent["far"]);
            h.sent.erase("far"); // else the log names each of these cancels
            if (bar < 5) h.send("far", next);
        }, row.expected});
    };
    for (const auto& row : twice) {
        add(row, "", Far::None);
        add(row, ", with a move between them", Far::Moves);
        add(row, ", with a cancel behind them", Far::Anew);
        add(row, ", with a target between them", Far::Target);
    }
    return play(all);
}

// Under the rule "any" a close closes each lot by itself. On bar 1 orders of the host go to the queue ahead of the
// script's calls. So the script trades as it does alone when it holds from the start what they leave: "make the script's
// calls of that calculation again, all of them and in their order, on the position that it leaves"
// (docs/order-machine.md, *Into the book*).
struct Ahead {
    const char* name;
    double held; // by `a`, from bar 1 on
    std::function<void(Host&)> host, script; // on bar 1
    std::function<void(Host&)> left; // what the host's orders leave, as entries of a script
    std::string does; // what those calls do then, and the position at the end
    std::string opens, closed; // the log ahead of that and behind it
    std::string opens_alone, closed_alone;
    Setup setup = any;
};
std::function<void(Host&)> trades_own(double units) {
    return [units](Host& h) { h.send("own", Host::order(no::Transact{units})); };
}
std::function<void(Host&)> holds(const char* id, double units) {
    return [id, units](Host& h) { h.enter(id, units); };
}
std::function<void(Host&)> close_then_enter(double units) {
    return [units](Host& h) { h.strategy_close_all(); h.enter("b", units); };
}
std::function<void(Host&)> enter_then_close(double units) {
    return [units](Host& h) { h.enter("b", units); h.strategy_close_all(); };
}
void close_all(Host& h) { h.strategy_close_all(); }
void sells(Host& h, double units) {
    h.names.insert("s");
    h.strategy_order("s", false, units);
}

const std::string turned = "1 a 0/3@110, 2 own 3/-2@120, ", two_short = "1 own 0/-2@110, ",
                  cut = "1 a 0/-5@110, 2 own 1/0@120, ", four_short = "1 a 0/-4@110, ",
                  one_sold = "1 a 0/3@110, 2 own 1/0@120, ", all_closed = "1 a 0/3@110, 2 flat 3/0@120, ";
void closes_all(Host& h) { h.send("flat", Host::flatten()); }
const std::vector<Ahead> ahead{
    {"five short, one is bought, then a close and an entry", -5, trades_own(1), close_then_enter(5), holds("a", -4),
     "2 close 4/0@120, 2 b 0/5@120, holds 5, ", cut, "-1 a 110>120 own 2=-10, -4 a 110>120 close 2=-40",
     four_short, "-4 a 110>120 close 2=-40"},
    {"the same, the close by name", -5, trades_own(1), [](Host& h) { h.strategy_close("a"); h.enter("b", 5); },
     holds("a", -4), "2 close 4/0@120, 2 b 0/5@120, holds 5, ", cut,
     "-1 a 110>120 own 2=-10, -4 a 110>120 close 2=-40", four_short, "-4 a 110>120 close 2=-40"},
    {"the same, the entry first", -5, trades_own(1), enter_then_close(5), holds("a", -4),
     "2 b 4/5@120, holds 5, ", cut, "-1 a 110>120 own 2=-10, -4 a 110>120 b 2=-40",
     four_short, "-4 a 110>120 b 2=-40"},
    {"three long, five are sold, then a close", 3, trades_own(-5), close_all, holds("own", -2),
     "2 close 2/0@120, holds 0, ", turned, "3 a 110>120 own 2=30, -2 own 120>120 close 2=0",
     two_short, "-2 own 110>120 close 2=-20"},
    // The entry reverses what is there at its turn, so nothing is left for the close behind it.
    {"three long, five are sold, then an entry of two and a close", 3, trades_own(-5), enter_then_close(2),
     holds("own", -2), "2 b 2/2@120, holds 2, ", turned, "3 a 110>120 own 2=30, -2 own 120>120 b 2=0",
     two_short, "-2 own 110>120 b 2=-20"},
    {"the same, the close first", 3, trades_own(-5), close_then_enter(2), holds("own", -2),
     "2 close 2/0@120, 2 b 0/2@120, holds 2, ", turned, "3 a 110>120 own 2=30, -2 own 120>120 close 2=0",
     two_short, "-2 own 110>120 close 2=-20"},
    {"the same with a sale behind the close", 3, trades_own(-5), close_then_enter(-2), holds("own", -2),
     "2 close 2/0@120, 2 b 0/-2@120, holds -2, ", turned, "3 a 110>120 own 2=30, -2 own 120>120 close 2=0",
     two_short, "-2 own 110>120 close 2=-20"},
    {"three long, all is closed, two are sold, then a close", 3, [](Host& h) {
        h.send("flat", Host::flatten());
        h.send("own", Host::order(no::Transact{-2}));
    }, close_all, holds("own", -2), "2 close 2/0@120, holds 0, ", "1 a 0/3@110, 2 flat 3/0@120, 2 own 0/-2@120, ",
     "3 a 110>120 flat 2=30, -2 own 120>120 close 2=0", two_short, "-2 own 110>120 close 2=-20"},
    // The exit at a price has its turn later, for what the close of a part leaves of its lot.
    {"three long, one is sold, then an exit and a close of one", 3, trades_own(-1),
     [](Host& h) { h.leave("x", "a", 130, none); h.strategy_close("a", "", 1); }, holds("a", 2),
     "2 close 1/0@120, 3 x 1/0@130, holds 0, ", one_sold,
     "1 a 110>120 own 2=10, 1 a 110>120 close 2=10, 1 a 110>130 x 3=20",
     "1 a 0/2@110, ", "1 a 110>120 close 2=10, 1 a 110>130 x 3=20"},
    {"the same, the close first", 3, trades_own(-1),
     [](Host& h) { h.strategy_close("a", "", 1); h.leave("x", "a", 130, none); }, holds("a", 2),
     "2 close 1/0@120, 3 x 1/0@130, holds 0, ", one_sold,
     "1 a 110>120 own 2=10, 1 a 110>120 close 2=10, 1 a 110>130 x 3=20",
     "1 a 0/2@110, ", "1 a 110>120 close 2=10, 1 a 110>130 x 3=20"},
    // "A later close puts an older one on the same lots to sleep" (the same page, rule 7). The older one has all of `a`
    // in the book, so neither trades there.
    {"three long, one is bought, then a close of all and one by name", 3, trades_own(1),
     [](Host& h) { h.strategy_close_all(); h.strategy_close("a"); },
     [](Host& h) { h.enter("a", 3); h.enter("own", 1); }, "2 close 1/0@120, holds 3, ",
     "1 a 0/3@110, 2 own 0/1@120, ", "1 own 120>120 close 2=0",
     "1 a 0/3@110, 1 own 0/1@110, ", "1 own 110>120 close 2=10"},
    // This sale finds nothing left in that book, so it has its own unit alone.
    {"three long, one is sold, then a close of all, a sale and a close by name", 3, trades_own(-1),
     [](Host& h) { h.strategy_close_all(); h.enter("b", -1); h.strategy_close("a"); }, holds("a", 2),
     "2 b 1/0@120, holds 1, ", one_sold, "1 a 110>120 own 2=10, 1 a 110>120 b 2=10",
     "1 a 0/2@110, ", "1 a 110>120 b 2=10"},
    // Without that rule a close is one order. The price of this exit is met on each lot. "The exits of every lot that
    // loses units in the book fall asleep" (the same page, *Into the book*), so none trades beside a call that takes
    // its lot, and behind a call it gets what that leaves.
    {"one order for all: five are sold, then an exit that is met and a close", 3, trades_own(-5),
     [](Host& h) { h.leave("x", "", none, 105); h.strategy_close_all(); }, holds("own", -2),
     "2 close 2/0@120, holds 0, ", turned, "3 a 110>120 own 2=30, -2 own 120>120 close 2=0",
     two_short, "-2 own 110>120 close 2=-20", fifo},
    {"the same, the close first", 3, trades_own(-5),
     [](Host& h) { h.strategy_close_all(); h.leave("x", "", none, 105); }, holds("own", -2),
     "2 close 2/0@120, holds 0, ", turned, "3 a 110>120 own 2=30, -2 own 120>120 close 2=0",
     two_short, "-2 own 110>120 close 2=-20", fifo},
    {"the same with an entry in place of the close", 3, trades_own(-5),
     [](Host& h) { h.enter("b", 1); h.leave("x", "", none, 105); }, holds("own", -2),
     "2 b 2/1@120, holds 1, ", turned, "3 a 110>120 own 2=30, -2 own 120>120 b 2=0",
     two_short, "-2 own 110>120 b 2=-20", fifo},
    {"the same with the entry behind the exit", 3, trades_own(-5),
     [](Host& h) { h.leave("x", "", none, 105); h.enter("b", 1); }, holds("own", -2),
     "2 b 2/1@120, holds 1, ", turned, "3 a 110>120 own 2=30, -2 own 120>120 b 2=0",
     two_short, "-2 own 110>120 b 2=-20", fifo},
    {"one order for all: one is bought, then an exit that is met and a close", 3, trades_own(1),
     [](Host& h) { h.leave("x", "", none, 125); h.strategy_close_all(); },
     [](Host& h) { h.enter("a", 3); h.enter("own", 1); }, "2 close 4/0@120, holds 0, ",
     "1 a 0/3@110, 2 own 0/1@120, ", "3 a 110>120 close 2=30, 1 own 120>120 close 2=0",
     "1 a 0/3@110, 1 own 0/1@110, ", "3 a 110>120 close 2=30, 1 own 110>120 close 2=10", fifo},
    // Nothing at market waits, so nobody measures the calls anew. The exit has its turn where its price is met on the
    // lot of the host: at the opening of that lot, or one bar later.
    {"five are sold, then only an exit that is met where that lot opens", 3, trades_own(-5),
     [](Host& h) { h.leave("x", "", none, 105); }, holds("own", -2), "2 x 2/0@120, holds 0, ", turned,
     "3 a 110>120 own 2=30, -2 own 120>120 x 2=0", two_short, "-2 own 110>120 x 2=-20", fifo},
    {"the same with an exit that is met one bar later", 3, trades_own(-5),
     [](Host& h) { h.leave("x", "", none, 125); }, holds("own", -2), "3 x 2/0@130, holds 0, ", turned,
     "3 a 110>120 own 2=30, -2 own 120>130 x 3=-20", two_short, "-2 own 110>130 x 3=-40", fifo},
    // Here a sale takes one unit. The exit trades behind it, for the unit that is left.
    {"one order for all: one is sold, then a sale and an exit that is met", 3, trades_own(-1),
     [](Host& h) { sells(h, 1); h.leave("y", "a", none, 125); }, holds("a", 2),
     "2 s 1/0@120, 2 y 1/0@120, holds 0, ", one_sold,
     "1 a 110>120 own 2=10, 1 a 110>120 s 2=10, 1 a 110>120 y 2=10",
     "1 a 0/2@110, ", "1 a 110>120 s 2=10, 1 a 110>120 y 2=10", fifo},
    {"the same, the exit first", 3, trades_own(-1),
     [](Host& h) { h.leave("y", "a", none, 125); sells(h, 1); }, holds("a", 2),
     "2 s 1/0@120, 2 y 1/0@120, holds 0, ", one_sold,
     "1 a 110>120 own 2=10, 1 a 110>120 s 2=10, 1 a 110>120 y 2=10",
     "1 a 0/2@110, ", "1 a 110>120 s 2=10, 1 a 110>120 y 2=10", fifo},
    // One id is called twice. What the first call has played stays in the book, so the second one has less to close.
    {"one id: five are sold, then an entry at market and the same at a limit", 3, trades_own(-5),
     [](Host& h) { h.enter("b", 1); h.enter("b", 1, 125); }, holds("own", -2), "2 b 1/0@120, holds -1, ", turned,
     "3 a 110>120 own 2=30, -1 own 120>120 b 2=0", two_short, "-1 own 110>120 b 2=-10", fifo},
    {"one id: five are sold, then an order and an entry", 3, trades_own(-5),
     [](Host& h) { h.names.insert("b"); h.strategy_order("b", true, 1); h.enter("b", 1); }, holds("own", -2),
     "2 b 2/0@120, holds 0, ", turned, "3 a 110>120 own 2=30, -2 own 120>120 b 2=0",
     two_short, "-2 own 110>120 b 2=-20", fifo},
    // The second call plays a sale of two there, so the third one has one to close.
    {"one id: five are sold, then an entry three times", 3, trades_own(-5),
     [](Host& h) { for (int i = 0; i < 3; ++i) h.enter("b", 1); }, holds("own", -2),
     "2 b 2/0@120, holds 0, ", turned, "3 a 110>120 own 2=30, -2 own 120>120 b 2=0",
     two_short, "-2 own 110>120 b 2=-20", fifo},
    {"one id: five are sold, then an entry five hundred times, each with one unit more", 3, trades_own(-5),
     [](Host& h) { for (int i = 1; i <= 500; ++i) h.enter("b", i); }, holds("own", -2),
     "2 b 2/498@120, holds 498, ", turned, "3 a 110>120 own 2=30, -2 own 120>120 b 2=0",
     two_short, "-2 own 110>120 b 2=-20", fifo},
    // Two sales of one leave three short in that book, and nothing for the exit.
    {"one id: one is sold, then an entry twice and an exit that is met", 3, trades_own(-1),
     [](Host& h) { h.enter("b", -1); h.enter("b", -1); h.leave("y", "", none, 125); }, holds("a", 2),
     "2 b 1/0@120, holds 1, ", one_sold, "1 a 110>120 own 2=10, 1 a 110>120 b 2=10",
     "1 a 0/2@110, ", "1 a 110>120 b 2=10", fifo},
    // "Same function, group, prices and units: take the new comment and keep the queue place" (the same page). Ahead of
    // the calls these were other units, now they are the same. So the exit was called behind its entry.
    {"one id: all is closed, then an entry, its exit and the entry again", 3, closes_all,
     [](Host& h) { h.enter("a", -1); h.leave("y", "a", none, 105); h.enter("a", -1); }, [](Host&) {},
     "2 a 0/-1@120, 2 y 1/0@120, holds 0, ", all_closed, "3 a 110>120 flat 2=30, -1 a 120>120 y 2=0",
     "", "-1 a 120>120 y 2=0", fifo},
    {"one id: all is closed, then two entries and the first one again", 3, closes_all,
     [](Host& h) { h.enter("c", -1); h.enter("b", -1); h.enter("c", -1); }, [](Host&) {},
     "2 c 0/-1@120, 2 b 0/-1@120, holds -2", all_closed, ", 3 a 110>120 flat 2=30", "", "", fifo},
    // "Different units send it to the back" (the same page).
    {"the same with other units", 3, closes_all,
     [](Host& h) { h.enter("c", -1); h.enter("b", -1); h.enter("c", -2); }, [](Host&) {},
     "2 b 0/-1@120, 2 c 0/-2@120, holds -3", all_closed, ", 3 a 110>120 flat 2=30", "", "", fifo},
    // Here the first call closes two behind the host's order, and the second one finds nothing to close.
    {"the same with units that are no longer the same", -1, trades_own(3),
     [](Host& h) { h.enter("c", -1); h.enter("b", -1); h.enter("c", -1); }, holds("own", 2),
     "2 b 1/0@120, 2 c 1/0@120, holds 0, ", "1 a 0/-1@110, 2 own 1/2@120, ",
     "-1 a 110>120 own 2=-10, 1 own 120>120 b 2=0, 1 own 120>120 c 2=0",
     "1 own 0/2@110, ", "1 own 110>120 b 2=10, 1 own 110>120 c 2=10", fifo},
    // A limit on the position. At the calls more is held than it allows, so they get units below zero there. Behind the
    // host's order they are made again, and there the limit leaves them room.
    {"all is closed, then a purchase under a limit of one", 3, closes_all,
     [](Host& h) { h.set_pine_risk_max_position_size(1); h.enter("b", 1); }, [](Host&) {},
     "2 b 0/1@120, holds 1", all_closed, ", 3 a 110>120 flat 2=30", "", "", fifo},
    {"the same at a stop that is met two bars later", 3, closes_all,
     [](Host& h) { h.set_pine_risk_max_position_size(1); h.enter("b", 1, none, 140); }, [](Host&) {},
     "4 b 0/1@140, holds 1", all_closed, ", 3 a 110>120 flat 2=30", "", "", fifo},
    {"all is closed, then two sales under one id and a limit of two", 3, closes_all,
     [](Host& h) { h.set_pine_risk_max_position_size(2); h.enter("b", -1); h.enter("b", -1); }, [](Host&) {},
     "2 b 0/-1@120, holds -1", all_closed, ", 3 a 110>120 flat 2=30", "", "", fifo},
    // Here the host's order takes room from the entry.
    {"one is bought, then a purchase of two under a limit of three", 1, trades_own(1),
     [](Host& h) { h.set_pine_risk_max_position_size(3); h.enter("b", 2); },
     [](Host& h) { h.enter("a", 1); h.enter("own", 1); }, "2 b 0/1@120, holds 3",
     "1 a 0/1@110, 2 own 0/1@120, ", "", "1 a 0/1@110, 1 own 0/1@110, ", "", fifo},
    // All of it: the call would be refused, so its turn passes without a trade.
    {"two are bought, then a purchase of two under a limit of three", 1, trades_own(2),
     [](Host& h) { h.set_pine_risk_max_position_size(3); h.enter("b", 2); },
     [](Host& h) { h.enter("a", 1); h.enter("own", 2); }, "holds 3",
     "1 a 0/1@110, 2 own 0/2@120, ", "", "1 a 0/1@110, 1 own 0/2@110, ", "", fifo},
};

// This script calculates at each corner of a bar. It is 9,000 short from 100, so at 110 the account has 910,000 for a
// value of 990,000. What is missing is worth 727 units, and the margin call is for four times as many. The close of all
// gets the other 6,092. On the way from 110 to 111 a limit opens a lot of 400 while that call waits.
constexpr Setup at_each_corner{true, false, false, 0, 0, 1, true};
const Prices one_up{{100, 100, 100, 100}, {110, 111, 104, 108}, {109, 112, 105, 110}};
void close_beside_a_call(Host& h, int bar, bool of_host) {
    if (bar == 0 && !h.names.count("a")) {
        h.enter("a", -9000);
        if (of_host) h.send("own", Host::order(no::Transact{-400}, Limit{111}));
        h.names.insert("own");
        if (!of_host) h.strategy_order("own", false, 400, 111);
    }
    if (bar == 1 && h.names.insert("closed").second) h.strategy_close_all();
}
const std::string takes_that_lot =
    "0 a 0/-9000@100, 1 close 6092/0@110, 1 own 0/-400@111, 1 close 400/0@111, holds -2908, "
    "-6092 a 100>110 close 1=-60920, -400 own 111>111 close 1=0";

// The same close where the host's orders trade at different times. It has its turn at the opening of bar 2.
const std::vector<Scene> ahead_twice{
    // A close of all goes first to the lots without a name, and such a one the host has opened. Also where that lot
    // comes at the opening itself, since the close is called again behind it.
    {"three long, one is bought at once, then a close", any, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::order(no::Transact{1})); h.at_once("own"); h.strategy_close_all(); }
    }, "1 a 0/3@110, 1 own 0/1@110, 2 close 1/0@120, 2 close 3/0@120, holds 0, 1 own 110>120 close 2=10, "
       "3 a 110>120 close 2=30"},
    {"three long, one is bought, then a close", any, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::order(no::Transact{1})); h.strategy_close_all(); }
    }, "1 a 0/3@110, 2 own 0/1@120, 2 close 1/0@120, 2 close 3/0@120, holds 0, 1 own 120>120 close 2=0, "
       "3 a 110>120 close 2=30"},
    // One sells behind the calls at once, and one that is older has its turn at that opening, too.
    {"a close and an entry, and two sales of the host", any, steps, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("two", Host::order(no::Transact{-1}, Limit{120})); }
        if (bar != 1) return;
        h.strategy_close_all();
        h.enter("b", -2);
        h.send("one", Host::order(no::Transact{-1}));
        h.at_once("one");
    }, "1 a 0/3@110, 1 one 1/0@110, 2 two 1/0@120, 2 close 1/0@120, 2 b 0/-2@120, holds -2, 1 a 110>110 one 1=0, "
       "1 a 110>120 two 2=10, 1 a 110>120 close 2=10"},
    {"all is closed at once, and two are sold where the close has its turn", any, steps, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", Host::order(no::Transact{-2}, Limit{120})); }
        if (bar == 1) { h.strategy_close_all(); h.send("flat", Host::flatten()); h.at_once("flat"); }
    }, "1 a 0/3@110, 1 flat 3/0@110, 2 own 0/-2@120, 2 close 2/0@120, holds 0, 3 a 110>110 flat 1=0, "
       "-2 own 120>120 close 2=0"},
    {"all is closed, and two are sold in the notice of that fill", any, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("flat", Host::flatten()); h.strategy_close_all(); }
    }, "1 a 0/3@110, 2 flat 3/0@120, 2 own 0/-2@120, 2 close 2/0@120, holds 0, 3 a 110>120 flat 2=30, "
       "-2 own 120>120 close 2=0", [](Host& h, const std::string& filled) {
        if (filled != "flat") return;
        h.send("own", Host::order(no::Transact{-2}));
        h.at_once("own");
    }},
    // Its turn passes with nothing to close, and what is sold later stays.
    {"all is closed at once, and two are sold one bar later", any, steps, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", Host::order(no::Transact{-2}, Limit{130})); }
        if (bar == 1) { h.strategy_close_all(); h.send("flat", Host::flatten()); h.at_once("flat"); }
    }, "1 a 0/3@110, 1 flat 3/0@110, 3 own 0/-2@130, holds -2, 3 a 110>110 flat 1=0"},
    // Two closes of one lot: neither trades there, and what the older one has taken stays in the book, also behind an
    // order of the host. The sale between them counts on that book.
    {"a close of all, a sale and a close by name, and the host sells one at once", any, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar != 1) return;
        h.strategy_close_all();
        h.enter("b", -1);
        h.strategy_close("a");
        h.send("own", Host::order(no::Transact{-1}));
        h.at_once("own");
    }, "1 a 0/3@110, 1 own 1/0@110, 2 b 1/0@120, holds 1, 1 a 110>110 own 1=0, 1 a 110>120 b 2=10"},
    {"two lots, a close of the second, a sale and a close of all", any, steps, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 2); h.enter("b", 3); }
        if (bar == 1) { h.strategy_close("b"); h.enter("c", -1); h.strategy_close_all(); }
    }, "1 a 0/2@110, 1 b 0/3@110, 2 c 3/0@120, holds 2, 2 a 110>120 c 2=20, 1 b 110>120 c 2=10"},
    {"the same, and the host sells one of three at once", any, steps, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.enter("b", 3); }
        if (bar != 1) return;
        h.strategy_close("b");
        h.enter("c", -1);
        h.strategy_close_all();
        h.send("own", Host::order(no::Transact{-1}));
        h.at_once("own");
    }, "1 a 0/3@110, 1 b 0/3@110, 1 own 1/0@110, 2 c 3/0@120, holds 2, 1 a 110>110 own 1=0, 2 a 110>120 c 2=20, "
       "1 b 110>120 c 2=10"},
    // One close that is called twice: the first call has taken all in that book, so the second one finds nothing.
    {"a close of all that is called twice", any, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 2);
        if (bar == 1) { h.strategy_close_all(); h.strategy_close_all(); }
    }, "1 a 0/2@110, holds 2"},
    {"the same, and the host sells one of three at once", any, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar != 1) return;
        h.strategy_close_all();
        h.strategy_close_all();
        h.send("own", Host::order(no::Transact{-1}));
        h.at_once("own");
    }, "1 a 0/3@110, 1 own 1/0@110, holds 2, 1 a 110>110 own 1=0"},
    {"the same, and the host turns the position at once", any, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar != 1) return;
        h.strategy_close_all();
        h.strategy_close_all();
        h.send("own", Host::order(no::Transact{-5}));
        h.at_once("own");
    }, "1 a 0/3@110, 1 own 3/-2@110, holds -2, 3 a 110>110 own 1=0"},
    // The host's order trades between the calls and that opening. It opens the lot on which the exit is met.
    {"an exit that is met and a close of all in one order, and the host turns the position at once", fifo, steps,
     [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar != 1) return;
        h.leave("x", "", none, 105);
        h.strategy_close_all();
        h.send("own", Host::order(no::Transact{-5}));
        h.at_once("own");
    }, "1 a 0/3@110, 1 own 3/-2@110, 2 close 2/0@120, holds 0, 3 a 110>110 own 1=0, -2 own 110>120 close 2=-20"},
    // "A collected order keeps its units even if its lot disappears" (the same page, rule 13), so the exit of the first
    // lot opens the other side here. It does so in a script alone, and just so behind an order of the host.
    {"two lots, then a sale and an exit of each that is met", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 2); h.enter("b", 3); }
        if (bar == 1) { sells(h, 3); h.leave("y", "", none, 125); }
    }, "1 a 0/2@110, 1 b 0/3@110, 2 s 3/0@120, 2 y 2/0@120, 2 y 0/-2@120, holds -2, 2 a 110>120 s 2=20, "
       "1 b 110>120 s 2=10, 2 b 110>120 y 2=20"},
    {"the same where the host sells one of them first", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.enter("b", 3); }
        if (bar == 1) { h.send("own", Host::reduce(1)); sells(h, 3); h.leave("y", "", none, 125); }
    }, "1 a 0/3@110, 1 b 0/3@110, 2 own 1/0@120, 2 s 3/0@120, 2 y 2/0@120, 2 y 0/-2@120, holds -2, "
       "1 a 110>120 own 2=10, 2 a 110>120 s 2=20, 1 b 110>120 s 2=10, 2 b 110>120 y 2=20"},
    // A margin call of the account waits while the host's order opens a lot. The close of the script has its turn there
    // as it has on a lot of the script itself.
    {"a close beside a margin call, and the host opens a lot", at_each_corner, one_up,
     [](Host& h, int bar) { close_beside_a_call(h, bar, true); }, takes_that_lot},
    {"the same, the script alone", at_each_corner, one_up,
     [](Host& h, int bar) { close_beside_a_call(h, bar, false); }, takes_that_lot},
};

int play_ahead() {
    std::vector<Scene> all = ahead_twice;
    std::deque<std::string> names; // the scenes only point to them
    for (const auto& row : ahead) {
        all.push_back({row.name, row.setup, steps, [&row](Host& h, int bar) {
            if (bar == 0) h.enter("a", row.held);
            if (bar == 1) { row.host(h); row.script(h); }
        }, row.opens + row.does + row.closed});
        all.push_back({names.emplace_back(row.name + std::string(", the script alone")).c_str(), row.setup, steps,
                       [&row](Host& h, int bar) {
            if (bar == 0) row.left(h);
            if (bar == 1) row.script(h);
        }, row.opens_alone + row.does + row.closed_alone});
    }
    return play(all);
}

// An entry waits for its price. The host closes what another call of the script has opened meanwhile. "It opens the
// units that its call asked for [...], also where that position was opened behind its call" (docs/order-machine.md,
// *Into the book*).
void sells_later(Host& h, int bar, no::Request request) {
    if (bar == 0) { h.enter("late", -1, 130); h.enter("a", 2); }
    if (bar == 1) h.send("own", std::move(request));
}
const std::vector<Scene> units_kept{
    {"an entry that was called while nothing was held", fifo, steps,
     [](Host& h, int bar) { sells_later(h, bar, Host::flatten()); },
     "1 a 0/2@110, 2 own 2/0@120, 3 late 0/-1@130, holds -1, 2 a 110>120 own 2=20"},
    {"the same, and one is left for it to close", fifo, steps,
     [](Host& h, int bar) { sells_later(h, bar, Host::reduce(1)); },
     "1 a 0/2@110, 2 own 1/0@120, 3 late 1/0@130, holds 0, 1 a 110>120 own 2=10, 1 a 110>130 late 3=20"},
    {"the same, and the host has turned the position", fifo, steps,
     [](Host& h, int bar) { sells_later(h, bar, Host::order(no::Transact{-3})); },
     "1 a 0/2@110, 2 own 2/-1@120, 3 late 0/-1@130, holds -2, 2 a 110>120 own 2=20"},
    {"the same beside a close of the script, any", any, steps, [](Host& h, int bar) {
        sells_later(h, bar, Host::order(no::Transact{-1}));
        if (bar == 1) h.strategy_close("a");
    }, "1 a 0/2@110, 2 own 1/0@120, 2 close 1/0@120, 3 late 0/-1@130, holds -1, 1 a 110>120 own 2=10, "
       "1 a 110>120 close 2=10"},
    // This one had two to close at its call. They are gone with the host's order.
    {"an entry that was called against what the host closes", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 2);
        if (bar == 1) { h.enter("late", -1, 130); h.send("own", Host::flatten()); }
    }, "1 a 0/2@110, 2 own 2/0@120, 3 late 0/-1@130, holds -1, 2 a 110>120 own 2=20"},
    {"the same with five units, of which the limit on the position leaves three", fifo, steps, [](Host& h, int bar) {
        h.set_pine_risk_max_position_size(3);
        if (bar == 0) h.enter("a", 2);
        if (bar == 1) { h.enter("late", -5, 130); h.send("own", Host::flatten()); }
    }, "1 a 0/2@110, 2 own 2/0@120, 3 late 0/-3@130, holds -3, 2 a 110>120 own 2=20"},
    // "A limit that the script has set since doesn't count" (the same page).
    {"an entry that waits while the script lowers that limit", fifo, steps, [](Host& h, int bar) {
        h.set_pine_risk_max_position_size(bar == 0 ? 5 : 1);
        if (bar == 0) { h.enter("late", -3, 130); h.enter("a", 2); }
        if (bar == 1) h.send("own", Host::flatten());
    }, "1 a 0/2@110, 2 own 2/0@120, 3 late 0/-3@130, holds -3, 2 a 110>120 own 2=20"},
    // `a` is called first and leaves room for one more unit. Later the host opens the other side and closes that again,
    // so there is room for both units (version 1.16.0 opens two as well where the host closes the lot of `a`).
    {"an entry that was called behind another one of its side", fifo, steps, [](Host& h, int bar) {
        h.set_pine_risk_max_position_size(3);
        if (bar == 0) { h.enter("a", -2); h.enter("late", -2, 140); }
        if (bar == 1) h.send("own", Host::order(no::Transact{5}));
        if (bar == 2) h.send("flat", Host::flatten());
    }, "1 a 0/-2@110, 2 own 2/3@120, 3 flat 3/0@130, 4 late 0/-2@140, holds -2, -2 a 110>120 own 2=-20, "
       "3 own 120>130 flat 3=30"},
    // Behind the first order of the host the limit leaves one unit below zero, and behind the second one both again.
    {"an entry that loses more than its units to the limit, and gets them back", fifo, steps, [](Host& h, int bar) {
        h.set_pine_risk_max_position_size(3);
        if (bar == 0) h.enter("a", 1);
        if (bar == 1) { h.enter("late", 2, none, 140); h.send("own", Host::order(no::Transact{3})); }
        if (bar == 2) h.send("back", Host::order(no::Transact{-3}));
    }, "1 a 0/1@110, 2 own 0/3@120, 3 back 3/0@130, 4 late 0/2@140, holds 3, 1 a 110>130 back 3=20, "
       "2 own 120>130 back 3=20"},
    // `b` is called in the notice of the first sale, with three held under a limit of two. The second sale still has
    // its turn ahead of it: "measure it again in the same way" (the same page).
    {"an entry called in a notice, and an older order makes room for it", fifo, steps, [](Host& h, int bar) {
        h.set_pine_risk_max_position_size(2);
        if (bar == 0) { h.names.insert("a"); h.strategy_order("a", true, 4); }
        if (bar != 1) return;
        sells(h, 1);
        h.names.insert("t");
        h.strategy_order("t", false, 3);
    }, "1 a 0/4@110, 2 s 1/0@120, 2 t 3/0@120, 2 b 0/1@120, holds 1, 1 a 110>120 s 2=10, 3 a 110>120 t 2=30",
     [](Host& h, const std::string& filled) { if (filled == "s") h.enter("b", 1); }},
    // The first call would have closed the two short, so the second one has its two units alone.
    {"an entry that was called twice", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 1);
        if (bar == 1) { h.send("own", Host::order(no::Transact{-3})); h.enter("b", 1); h.enter("b", 2); }
    }, "1 a 0/1@110, 2 own 1/-2@120, 2 b 2/0@120, holds 0, 1 a 110>120 own 2=10, -2 own 120>120 b 2=0"},
    {"the same, both times with two units", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 1);
        if (bar == 1) { h.send("own", Host::order(no::Transact{-3})); h.enter("b", 2); h.enter("b", 2); }
    }, "1 a 0/1@110, 2 own 1/-2@120, 2 b 2/0@120, holds 0, 1 a 110>120 own 2=10, -2 own 120>120 b 2=0"},
    // The same behind a script that has been alone in the run until then.
    {"an entry that was called twice, then the first order of the host at once", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 1);
        if (bar != 1) return;
        h.enter("b", 1);
        h.enter("b", 2);
        h.send("own", Host::order(no::Transact{-3}));
        h.at_once("own");
    }, "1 a 0/1@110, 1 own 1/-2@110, 2 b 2/0@120, holds 0, 1 a 110>110 own 1=0, -2 own 110>120 b 2=-20"},
    {"the same, both times with two units", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 1);
        if (bar != 1) return;
        h.enter("b", 2);
        h.enter("b", 2);
        h.send("own", Host::order(no::Transact{-3}));
        h.at_once("own");
    }, "1 a 0/1@110, 1 own 1/-2@110, 2 b 2/0@120, holds 0, 1 a 110>110 own 1=0, -2 own 110>120 b 2=-20"},
};

// The host closes the lot for which the script has just called an exit. "Its call stands on if it could be made now"
// (the same page): for a lot that the host's order opens, or for an order called before it.
void takes_profit(Host& h, const char* entry) { // 20 above the price at which a long lot opens
    h.names.insert("x");
    h.strategy_exit("x", entry, none, none, none, none, none, none, {}, none, {}, 20);
}
const std::vector<Scene> calls_stand{
    {"an exit of every lot, and the host turns the position", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar == 1) { h.send("own", Host::order(no::Transact{5})); takes_profit(h, ""); }
    }, "1 a 0/-3@110, 2 own 3/2@120, 4 x 2/0@140, holds 0, -3 a 110>120 own 2=-30, 2 own 120>140 x 4=40"},
    {"an entry, then an exit of every lot, and the host closes all", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar == 1) { h.send("own", Host::flatten()); h.enter("b", 2); takes_profit(h, ""); }
    }, "1 a 0/-3@110, 2 own 3/0@120, 2 b 0/2@120, 4 x 2/0@140, holds 0, -3 a 110>120 own 2=-30, "
       "2 b 120>140 x 4=40"},
    {"the same by the entry's name", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar == 1) { h.send("own", Host::flatten()); h.enter("a", 2); takes_profit(h, "a"); }
    }, "1 a 0/-3@110, 2 own 3/0@120, 2 a 0/2@120, 4 x 2/0@140, holds 0, -3 a 110>120 own 2=-30, "
       "2 a 120>140 x 4=40"},
    // The host takes one unit of the first lot. The exits trade in the order of the lots, as they were called.
    {"an exit of every lot, and the host cuts the first one", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.enter("b", 1); }
        if (bar == 1) { h.send("own", Host::reduce(1)); h.leave("x", "", 130, none); }
    }, "1 a 0/3@110, 1 b 0/1@110, 2 own 1/0@120, 3 x 2/0@130, 3 x 1/0@130, holds 0, 1 a 110>120 own 2=10, "
       "2 a 110>130 x 3=40, 1 b 110>130 x 3=20"},
    // Here nothing was there to carry the exit when it was called.
    {"an exit of every lot, then an entry, and the host closes all", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar == 1) { h.send("own", Host::flatten()); takes_profit(h, ""); h.enter("b", 2); }
    }, "1 a 0/-3@110, 2 own 3/0@120, 2 b 0/2@120, holds 2, -3 a 110>120 own 2=-30"},
    // The host turns the position with two orders. The exit stands as behind the one of the first scene.
    {"an exit of every lot, and the host turns the position with two orders", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar == 1) {
            h.send("flat", Host::order(no::Transact{3}));
            h.send("own", Host::order(no::Transact{2}));
            takes_profit(h, "");
        }
    }, "1 a 0/-3@110, 2 flat 3/0@120, 2 own 0/2@120, 4 x 2/0@140, holds 0, -3 a 110>120 flat 2=-30, "
       "2 own 120>140 x 4=40"},
    {"the same with two orders sent behind the call", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar != 1) return;
        takes_profit(h, "");
        h.send("flat", Host::order(no::Transact{3}));
        h.send("own", Host::order(no::Transact{2}));
    }, "1 a 0/-3@110, 2 flat 3/0@120, 2 own 0/2@120, 4 x 2/0@140, holds 0, -3 a 110>120 flat 2=-30, "
       "2 own 120>140 x 4=40"},
    {"the same, and both trade at once", any, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar != 1) return;
        takes_profit(h, "");
        h.send("flat", Host::flatten());
        h.at_once("flat");
        h.send("own", Host::order(no::Transact{2}));
        h.at_once("own");
    }, "1 a 0/-3@110, 1 flat 3/0@110, 1 own 0/2@110, 3 x 2/0@130, holds 0, -3 a 110>110 flat 1=0, "
       "2 own 110>130 x 3=40"},
    // With all closed at once the call could not be made: at the next opening the other order still waits.
    {"the host closes all at once and opens at the next opening", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar != 1) return;
        takes_profit(h, "");
        h.send("flat", Host::flatten());
        h.at_once("flat");
        h.send("own", Host::order(no::Transact{2}));
    }, "1 a 0/-3@110, 1 flat 3/0@110, 2 own 0/2@120, holds 2, -3 a 110>110 flat 1=0"},
    // Under ANY the host takes a part of the lot that the script closes. The exit of the other lot stands as before,
    // and so it did in version 1.16.0.
    {"a close of one lot, an exit of the other, and the host cuts the first", any, falls, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.enter("b", 3); }
        if (bar != 2) return;
        h.strategy_close("a");
        h.leave("x", "b", none, 105);
        h.send("own", Host::order(no::Transact{-1}));
        h.at_once("own");
    }, "1 a 0/3@110, 1 b 0/3@110, 2 own 1/0@120, 3 close 2/0@115, 3 x 3/0@105, holds 0, 1 a 110>120 own 2=10, "
       "2 a 110>115 close 3=10, 3 b 110>105 x 3=-15"},
    {"the same with an exit that was called a bar earlier", any, falls, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.enter("b", 3); }
        if (bar == 1) h.leave("x", "b", none, 105);
        if (bar != 2) return;
        h.strategy_close("a");
        h.send("own", Host::order(no::Transact{-1}));
        h.at_once("own");
    }, "1 a 0/3@110, 1 b 0/3@110, 2 own 1/0@120, 3 close 2/0@115, 3 x 3/0@105, holds 0, 1 a 110>120 own 2=10, "
       "2 a 110>115 close 3=10, 3 b 110>105 x 3=-15"},
    {"the same, and the host's order trades at the next opening", any, falls, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.enter("b", 3); }
        if (bar != 2) return;
        h.send("own", Host::order(no::Transact{-1}));
        h.strategy_close("a");
        h.leave("x", "b", none, 105);
    }, "1 a 0/3@110, 1 b 0/3@110, 3 own 1/0@115, 3 close 2/0@115, 3 x 3/0@105, holds 0, 1 a 110>115 own 3=5, "
       "2 a 110>115 close 3=10, 3 b 110>105 x 3=-15"},
};

// The way halts where it first comes to the start of a trail, and what waits has one more turn there. The tick is 1, and
// each of these starts lies between two ticks. "A native order keeps its level as it was sent, also between two ticks"
// (docs/pages/native-engine.md). So in that turn it goes by the price where the way stands, as in a program by itself
// and in version 1.16.0. Red before: the turn went by the tick, and each of these trails traded there, at 100 or at -1.
const Prices down_to_a_half{{100, 100, 100, 100}, {100, 100, 100, 100}, {100, 101, 99.5, 101}};
const Prices up_to_a_quarter{{100, 100, 100, 100}, {100, 100, 100, 100}, {100, 100.25, 99, 99}};
const Prices opens_below{{100, 100, 100, 100}, {100, 100, 100, 100}, {98.75, 98.75, 98.75, 98.75},
                         {98.75, 106, 98.75, 106}};
const Prices opens_above{{100, 100, 100, 100}, {100, 100, 100, 100}, {101.25, 101.25, 101.25, 101.25},
                         {101.25, 101.25, 95, 95}};
const Prices up_through_zero{{4, 4, 4, 4}, {4, 4, -1, -1}, {-1, 0.5, -3, -3}};
void one_and_its_trail(Host& h, int bar, double units, Trail trail) {
    if (bar == 0) h.enter("a", units);
    if (bar == 1) h.send("trail", Host::reduce(1, trail));
}

// Nor is such an order asked with the tick of a price anywhere else, but always with the price as it is.
constexpr Setup scaled{false, false, false, 0, 0, 1, false, false, false, false, true};
constexpr Setup scaled_trades{false, false, false, 0, 0, 1, false, false, true, false, true};
const Prices down_past_97{{98.75, 98.75, 98.75, 98.75}, {97.25, 97.25, 97.25, 97.25}, {97.25, 97.25, 96.75, 97.25}};
const Prices up_past_99{{98.5, 98.5, 98.5, 98.5}, {98.5, 98.5, 98.5, 98.5}, {98.5, 99.25, 98.5, 98.5}};
const Prices up_on_one_tick{{101.75, 101.75, 101.75, 101.75}, {101.75, 101.75, 101.75, 101.75},
                            {101.75, 102.25, 101.75, 101.75}};
const Prices opens_at_the_half{{4, 4, 4, 4}, {4, 4, -1.5, -1.5}, {-0.5, -0.5, -2, -2}, {-2, 1, -2, 1}};
const Prices turns_at_the_half{{4, 4, 4, 4}, {4, 4, -1.5, -1.5}, {-1.5, -0.5, -2, -2}, {-2, 1, -2, 1}};
const Prices still_at_a_half{{-2, -2, -2, -2}, {-3.5, -3.5, -3.5, -3.5}, {-3.5, -3.5, -3.5, -3.5}};
const Prices turns_beyond_zero{{4, 4, 4, 4}, {4, 4, 1, 1}, {1, 1, -0.25, 1}};
const Prices turns_at_zero{{4, 4, 4, 4}, {4, 4, -2, -2}, {-2, 0, -4.5, -4.5}};
const Prices down_to_a_start{{4, 4, 4, 4}, {4, 4, 4, 4}, {4, 4, 3, 3}, {3, 3, 0.5, 2}};
const Prices high_short_of_101{{100, 100, 100, 100}, {100, 100, 100, 100}, {100, 100.75, 100, 100}};
const Prices opens_short_of_101{{100, 100, 100, 100}, {100, 100, 100, 100}, {100.75, 100.75, 100, 100}};
const Prices jumps_short_of_101{{100, 100, 100, 100}, {100, 100, 100, 100}, {99, 100.75, 99, 99}};
const Prices back_up_to_100{{100, 100, 100, 100}, {100, 100, 98.75, 98.75}, {98.75, 100, 98.75, 98.75}};
void one_and_its_close(Host& h, int bar, double units, no::Trigger trigger) {
    if (bar == 0) h.enter("a", units);
    if (bar == 1) h.send("own", Host::reduce(1, std::move(trigger)));
}
void beside_a_trail_from_101(Host& h, int bar, no::Trigger trigger) {
    one_and_its_close(h, bar, 3, std::move(trigger));
    if (bar != 1) return;
    h.names.insert("x");
    h.strategy_exit("x", "a", none, none, none, 5, 101, none, {}, 1);
}
const std::vector<Scene> between_two_ticks{
    {"the trail of a short that starts where the way turns", fifo, down_to_a_half,
     [](Host& h, int bar) { one_and_its_trail(h, bar, -1, Trail{0, 99.5}); },
     "1 a 0/-1@100, 2 trail 1/0@99.5, holds 0, -1 a 100>99.5 trail 2=0.5"},
    {"the start of one that runs already, and its stop behind that", fifo, opens_below,
     [](Host& h, int bar) { one_and_its_trail(h, bar, -1, Trail{1, 99.5}); },
     "1 a 0/-1@100, 3 trail 1/0@99.75, holds 0, -1 a 100>99.75 trail 3=0.25"},
    {"the trail of a long that starts where the way turns", fifo, up_to_a_quarter,
     [](Host& h, int bar) { one_and_its_trail(h, bar, 1, Trail{0, 100.25}); },
     "1 a 0/1@100, 2 trail 1/0@100.25, holds 0, 1 a 100>100.25 trail 2=0.25"},
    {"the start of a long's that runs already, and its stop behind that", fifo, opens_above,
     [](Host& h, int bar) { one_and_its_trail(h, bar, 1, Trail{1, 100.375}); },
     "1 a 0/1@100, 3 trail 1/0@100.25, holds 0, 1 a 100>100.25 trail 3=0.25"},
    {"a start below zero, and the way goes on up", fifo, up_through_zero,
     [](Host& h, int bar) { one_and_its_trail(h, bar, 1, Trail{0, -0.75}); },
     "1 a 0/1@4, 2 trail 1/0@0.5, holds 0, 1 a 4>0.5 trail 2=-3.5"},

    // "A later print that jumps over the limit fills it at the limit's own price" (the same page). Red before: at a trade
    // on the tick of the limit, or on the tick of the trade before, the order paid the price of that trade.
    {"a limit to buy that a single trade jumps over on its own tick", trades, down_past_97, [](Host& h, int bar) {
        if (bar == 0) h.send("own", Host::order(no::Transact{1}, Limit{97}));
    }, "2 own 0/1@97, holds 1"},
    {"a limit to sell that a single trade jumps over on its own tick", trades, up_past_99, [](Host& h, int bar) {
        if (bar == 0) h.send("own", Host::order(no::Transact{-1}, Limit{99}));
    }, "2 own 0/-1@99, holds -1"},
    {"a limit between two single trades on one tick", trades, up_on_one_tick, [](Host& h, int bar) {
        if (bar == 0) h.send("own", Host::order(no::Transact{-1}, Limit{101.9}));
    }, "2 own 0/-1@101.9, holds -1"},
    // A print at -0.5 counts for the tick of -1: "A half goes away from zero in the first step" (docs/order-machine.md,
    // "Prices on ticks"). A level there counts for the tick of 0. Each of these prices comes to the level and goes no
    // farther. Red before: nobody looked at the order there, and it traded at a later price or not at all.
    {"a stop at half a tick below zero where a bar opens", scaled, opens_at_the_half,
     [](Host& h, int bar) { one_and_its_close(h, bar, -1, Stop{-0.5}); },
     "1 a 0/-1@4, 2 own 1/0@-0.5, holds 0, -1 a 4>-0.5 own 2=4.5"},
    {"a stop there where the way turns", scaled, turns_at_the_half,
     [](Host& h, int bar) { one_and_its_close(h, bar, -1, Stop{-0.5}); },
     "1 a 0/-1@4, 2 own 1/0@-0.5, holds 0, -1 a 4>-0.5 own 2=4.5"},
    {"a stop there at a single trade", scaled_trades, opens_at_the_half,
     [](Host& h, int bar) { one_and_its_close(h, bar, -1, Stop{-0.5}); },
     "1 a 0/-1@4, 2 own 1/0@-0.5, holds 0, -1 a 4>-0.5 own 2=4.5"},
    {"the start of a trail there where the way turns", scaled, turns_at_the_half,
     [](Host& h, int bar) { one_and_its_close(h, bar, 1, Trail{0.25, -0.5}); },
     "1 a 0/1@4, 2 own 1/0@-0.75, holds 0, 1 a 4>-0.75 own 2=-4.75"},
    {"a limit behind a stop there where the way turns", scaled, turns_at_the_half,
     [](Host& h, int bar) { one_and_its_close(h, bar, -1, no::StopLimit{-0.5, -1}); },
     "1 a 0/-1@4, 2 own 1/0@-1, holds 0, -1 a 4>-1 own 2=5"},
    {"a limit at three ticks and a half below zero on a still bar", scaled, still_at_a_half, [](Host& h, int bar) {
        if (bar == 1) h.send("own", Host::order(no::Transact{-1}, Limit{-3.5}));
    }, "2 own 0/-1@-3.5, holds -1"},
    // For an order of the host "0 is a price like any other" (the same page), as it is for a program by itself. Red
    // before: where the way turned beyond 0, but on its tick, the limit paid that price.
    {"a limit at zero, and the way turns between two ticks beyond it", fifo, turns_beyond_zero,
     [](Host& h, int bar) { one_and_its_close(h, bar, -1, Limit{0}); },
     "1 a 0/-1@4, 2 own 1/0@0, holds 0, -1 a 4>0 own 2=4"},
    // So each of these stops trades at its own level (tests/test_host_orders_at_zero.cpp). Red before: where the first of
    // them was at 0, the way halted at -0.25, and both traded there.
    // expectation corrected: both at -4 -> at 0 and at -0.25, because a stop of the host at 0 hides none any more.
    {"a stop between two ticks behind one at zero", fifo, past_zero, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1, Stop{0})); h.send("far", Host::reduce(1, Stop{-0.25})); }
    }, "1 a 0/3@4, 2 own 1/0@0, 2 far 1/0@-0.25, holds 1, 1 a 4>0 own 2=-4, 1 a 4>-0.25 far 2=-4.25"},
    // expectation corrected: `far` at -4 -> at 0, because the way sees it there.
    {"a stop at zero behind one between two ticks", fifo, past_zero, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1, Stop{0.25})); h.send("far", Host::reduce(1, Stop{0})); }
    }, "1 a 0/3@4, 2 own 1/0@0.25, 2 far 1/0@0, holds 1, 1 a 4>0.25 own 2=-3.75, 1 a 4>0 far 2=-4"},
    // "A stop of the script at exactly 0 hides only the script's own stops behind it. One whose level the price has passed
    // unseen trades at the price where the bar's path stops next, also when it stops there for an order of the program"
    // (the same page). Red before: all four traded at -4.
    {"a stop of the script behind one of the host at zero", fifo, past_zero, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1, Stop{0})); h.leave("x", "a", none, -1); }
    }, "1 a 0/3@4, 2 own 1/0@0, 2 x 2/0@-1, holds 0, 1 a 4>0 own 2=-4, 2 a 4>-1 x 2=-10"},
    {"a stop of the host behind one of the script at zero", fifo, past_zero, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.leave("x", "a", none, 0); h.send("own", Host::reduce(1, Stop{-1})); }
    }, "1 a 0/3@4, 2 own 1/0@-1, 2 x 2/0@-1, holds 0, 1 a 4>-1 own 2=-5, 2 a 4>-1 x 2=-10"},
    // Its stop lies at 0 where the way turns.
    // expectation corrected: at -4.5 -> at 0, because the way sees the stop as it leaves that price.
    {"a trail without a distance, and the way turns at zero", fifo, turns_at_zero,
     [](Host& h, int bar) { one_and_its_close(h, bar, 1, Trail{0, std::nullopt}); },
     "1 a 0/1@4, 2 own 1/0@0, holds 0, 1 a 4>0 own 2=-4"},
    // The way has run past nothing that was sent behind 0. Such a limit pays the price at its turn, as in a program by
    // itself. Red before: it paid its own level, which the price had left before it was sent.
    {"a limit that the host sends when the way is behind zero", fifo, past_zero, [](Host& h, int bar) {
        if (bar == 1) h.send("own", Host::order(no::Transact{1}, Limit{-0.75}));
    }, "2 own 0/1@-0.75, 2 later 0/1@-4, holds 2", [](Host& h, const std::string& filled) {
        if (filled == "own") h.send("later", Host::order(no::Transact{1}, Limit{-0.25}));
    }},
    // The script's trail starts at 101, and 100.75 counts for that tick. The price itself never comes to 101. A native
    // order keeps its level "between two ticks, and the price it trades at isn't rounded to a tick" (the same page). Red
    // before: the limits sold at 101, and the trails had 101 as their best price and sold at 100.75.
    {"a limit behind a high that starts the script's trail on the next tick", fifo, high_short_of_101,
     [](Host& h, int bar) { beside_a_trail_from_101(h, bar, Limit{100.875}); }, "1 a 0/3@100, holds 3"},
    {"a trail at such a high", fifo, high_short_of_101,
     [](Host& h, int bar) { beside_a_trail_from_101(h, bar, Trail{0.25, std::nullopt}); },
     "1 a 0/3@100, 2 own 1/0@100.5, holds 2, 1 a 100>100.5 own 2=0.5"},
    {"a trail at such an opening", fifo, opens_short_of_101,
     [](Host& h, int bar) { beside_a_trail_from_101(h, bar, Trail{0.25, std::nullopt}); },
     "1 a 0/3@100, 2 own 1/0@100.5, holds 2, 1 a 100>100.5 own 2=0.5"},
    {"a limit behind such a trade that jumps over another limit", trades, jumps_short_of_101, [](Host& h, int bar) {
        beside_a_trail_from_101(h, bar, Limit{100.875});
        if (bar == 1) h.send("first", Host::reduce(1, Limit{100}));
    }, "1 a 0/3@100, 2 first 1/0@100, holds 2, 1 a 100>100 first 2=0"},
    // This limit pays 99.75 where the way comes to 98.75. "The trail of a child counts the limit's own price first all the
    // same" (the same page), and that hasn't reached 100. Red before: 99.75 counted for that tick, and the trail sold at
    // 98.75.
    {"a trail that starts just above the limit of its entry", a_tick_more, back_up_to_100, [](Host& h, int bar) {
        if (bar != 0) return;
        h.send("in", Host::order(no::Transact{1}, Limit{99.75}));
        h.send("own", h.after("in", Host::reduce(1, Trail{0, 100})));
    }, "1 in 0/1@99.75, 2 own 1/0@100, holds 0, 1 in 99.75>100 own 2=0.25"},
    // A trail of the host waits for its start. Red before: a start within a tick of 0 was none, and this trail closed at
    // once at 4.
    {"a trail that starts at three quarters of a tick", fifo, down_to_a_start,
     [](Host& h, int bar) { one_and_its_close(h, bar, -1, Trail{1, 0.75}); },
     "1 a 0/-1@4, 3 own 1/0@1.5, holds 0, -1 a 4>1.5 own 3=2.5"},

    // An order of the script counts in ticks. It has no turn at 99.5, and at 100 it comes behind the host's at 99.75.
    {"a stop of the script on the tick behind such a start", fifo, opens_below, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar == 1) { h.send("far", Host::reduce(1, Trail{20, 99.5})); h.send("own", Host::reduce(1, Stop{99.75})); }
        if (bar == 2) { h.names.insert("x"); h.strategy_exit("x", "a", none, 100, none, none, none, none, {}, 1); }
    }, "1 a 0/-3@100, 3 own 1/0@99.75, 3 x 1/0@100, holds -1, -1 a 100>99.75 own 3=0.25, -1 a 100>100 x 3=0"},
    // Nor has it one where the host sends something as its trail trades between two ticks. That looks there once more.
    {"a stop of the script behind what the host sends between two ticks", fifo, opens_below, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -5);
        if (bar == 1) { h.send("first", Host::reduce(1, Stop{99.75})); h.send("own", Host::reduce(1, Stop{99.875})); }
        if (bar == 2) { h.names.insert("x"); h.strategy_exit("x", "a", none, 100, none, none, none, none, {}, 1); }
    }, "1 a 0/-5@100, 3 first 1/0@99.75, 3 trail 1/0@99.75, 3 own 1/0@99.875, 3 x 1/0@100, holds -1, "
       "-1 a 100>99.75 first 3=0.25, -1 a 100>99.75 trail 3=0.25, -1 a 100>99.875 own 3=0.125, -1 a 100>100 x 3=0",
     [](Host& h, const std::string& filled) {
        if (filled == "first") h.send("trail", Host::reduce(1, Trail{0, std::nullopt}));
        if (filled == "trail") h.send("far", Host::reduce(1, Stop{150}));
    }},
};

// The run is saved behind two calls of one id, at market and then at a limit. Its host sends its first order in the
// notice of the next fill, and that buys two. The limit still sells the one unit of its call, since the first call has
// closed all that stood there.
class SavedBetween final : public source::PineStrategyHost {
public:
    bool traded = false;

    SavedBetween() {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000;
        config.pyramiding = 5;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("a", true, none, none, 3);
        if (pine_bar_index() != 1) return;
        strategy_entry("c", true, none, none, 1);
        strategy_entry("b", false, none, none, 1);
        strategy_entry("b", false, 130, none, 1);
    }
    void on_native_applied_event(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        if (fill.request().label != "c") return;
        const auto sent = submit(Host::order(no::Transact{2}));
        if (!sent.handle) return;
        const auto result = execute_current({*sent.handle, NativeCurrentPriceRule::AsPresented});
        traded = !std::holds_alternative<NativeCurrentRefusal>(result);
    }
    bool save_script_state(save::Writer&) const override { return true; }
    bool load_script_state(save::Reader&) override { return true; }
};
int play_saved() {
    std::vector<Bar> bars;
    for (const auto& p : steps)
        bars.push_back({p[0], p[1], p[2], p[3], 1, minute * static_cast<std::int64_t>(bars.size() + 1)});
    SavedBetween whole, loaded;
    std::size_t good = 0;
    try {
        if (!whole.stream_begin(bars.data(), 2, "1", "1")) throw std::runtime_error(whole.last_error());
        save::FileWriter file({"this build", "these settings", 0, whole.stream_state_hash()});
        save::save_run(whole, file);
        const auto bytes = file.finish();
        save::FileReader reader(bytes);
        reader.require("this build", "these settings");
        save::load_run(loaded, bars.data(), 2, "1", "1", reader);
        for (auto* run : {&whole, &loaded}) {
            for (std::size_t i = 2; i < bars.size(); ++i)
                if (!run->stream_push_bar(bars[i])) throw std::runtime_error(run->last_error());
            const double holds = run->live_position_size();
            if (run->traded && holds == 5) ++good;
            else std::cerr << "FAIL a run " << (run == &whole ? "that goes on" : "that was saved") << " holds " << holds
                           << (run->traded ? "" : ", and its host has not traded") << '\n';
        }
    } catch (const std::exception& error) {
        std::cerr << "FAIL a run that is saved between two calls: " << error.what() << '\n';
    }
    std::cout << good << " of 2 runs\n";
    return good == 2 ? 0 : 1;
}

// A loop calls one id five hundred times. Beside the order that waits no more than two of them stay on record.
int play_loop() {
    pine::orders::Desk desk{order_machine::Market{1, 1}};
    desk.start_calculation(100);
    std::size_t most = 0;
    for (int i = 1; i <= 500; ++i) {
        pine::orders::Call call;
        call.key = call.lot_id = "b";
        call.function = pine::orders::Entry;
        desk.entry(call, order_machine::Side::Buy, static_cast<double>(i), 1);
        std::size_t rows = 0;
        desk.each_earlier([&rows](const auto&, auto, bool) { ++rows; });
        most = std::max(most, rows);
    }
    const bool good = most == 2 && desk.orders().size() == 1 && desk.orders()[0].steps == 500;
    if (!good) std::cerr << "FAIL a loop that calls one id keeps " << most << " orders on record\n";
    std::cout << (good ? 1 : 0) << " of 1 loop\n";
    return good ? 0 : 1;
}
}  // namespace

int main() {
    return play(scenes) | play_twice() | play_ahead() | play(units_kept) | play(calls_stand) | play(between_two_ticks)
        | play_saved() | play_loop();
}
