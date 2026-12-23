// SPDX-License-Identifier: Apache-2.0
// Where the native orders beside a script trade otherwise than in version 1.16.0. That version
// gave the script's order its turn first at one price, also when the host had sent its order
// before, and half a tick before its price was reached. It refused every opening of the host at its
// turn. Now one queue holds the orders of both: the way decides, and at one price the order of
// sending.
#include "host_order_scenes.hpp"

namespace {
using namespace host_order_scenes;
using no::Limit;
using no::Stop;
using no::Trail;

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
    // By name the script reaches none of them. The lot goes by the number of its request, and a text
    // with the same digits is another name.
    {"a close of the script by the number of the host's lot", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.send("own", Host::order(no::Transact{2}));
        if (bar == 1) h.strategy_close(std::to_string(h.opened["own"].incarnation));
    }, "1 own 0/2@110, holds 2"},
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
};
}  // namespace

int main() { return play(scenes); }
