// SPDX-License-Identifier: Apache-2.0
// Where the native orders beside a script trade otherwise than in version 1.16.0. That version
// gave the script's order its turn first at one price, also when the host had sent its order
// before, and half a tick before its price was reached. It refused every opening of the host at its
// turn. Now one queue holds the orders of both: the way decides, and at one price the order of
// sending.
#include "host_order_scenes.hpp"

#include <deque>

namespace {
using namespace host_order_scenes;
using no::Limit;
using no::Stop;
using no::Trail;

constexpr Setup trades{false, false, false, 0, 0, 1, false, false, true};
constexpr Setup trades_on_close{false, true, false, 0, 0, 1, false, false, true};
constexpr Setup slips_on_close{false, true, false, 1};
constexpr Setup each_day{false, false, false, 0, 0, 1, false, false, false, true};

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
    {"a sale where only a lot below zero is held", fifo, steps, [](Host& h, int bar) {
        h.set_pine_risk_max_position_size(5);
        if (bar == 0) h.send("own", Host::order(no::Transact{12}));
        if (bar == 1) { h.enter("b", 1, none, 140); h.send("all", Host::flatten()); }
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
    // Five entries on one side are all that this script may have. Those that are held count at its
    // call. Those that still wait there do not.
    {"the host's openings count for the limit on entries", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) for (int i = 0; i < 5; ++i) h.send("own", Host::order(no::Transact{1}));
        if (bar == 1) h.enter("a", 1);
    }, "1 own 0/1@110, 1 own 0/1@110, 1 own 0/1@110, 1 own 0/1@110, 1 own 0/1@110, holds 5"},
    {"the host's openings that still wait don't count for it", fifo, steps, [](Host& h, int bar) {
        if (bar != 0) return;
        for (int i = 0; i < 5; ++i) h.send("own", Host::order(no::Transact{1}));
        h.enter("a", 1);
    }, "1 own 0/1@110, 1 own 0/1@110, 1 own 0/1@110, 1 own 0/1@110, 1 own 0/1@110, 1 a 0/1@110, holds 6"},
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
}  // namespace

int main() { return play(scenes) | play_twice(); }
