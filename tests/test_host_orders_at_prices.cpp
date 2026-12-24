// SPDX-License-Identifier: Apache-2.0
// The prices of the native orders that a C++ host sends beside its script's calls. The script's
// orders count in whole ticks, here of 1. A host's order keeps its level where it was sent, also
// between two ticks, and pays the price that it meets. The test uses only calls that version 1.16.0
// already had, and each expected line is what that version answers.
#include "host_order_scenes.hpp"

namespace {
using namespace host_order_scenes;
using no::Limit;
using no::Stop;
using no::StopLimit;
using no::Trail;

constexpr Setup slips{false, false, false, 2};
constexpr Setup one_tick_through{false, false, false, 0, 1};
constexpr Setup tenths{false, false, false, 0, 0, 0.1};
constexpr Setup one_tick_through_in_fives{false, false, false, 0, 1, 1, false, true};
// Up by a tick of 0.1 and down by two. A tick of 0.1 is no double: 1001 of them are not 100.1.
const Prices around{{100, 100, 100, 100}, {100.2, 100.2, 100.2, 100.2}, {100.2, 100.3, 100, 100.2},
                    {100.2, 100.2, 100.2, 100.2}};
// Five smaller bars for each bar of the chart. One of the third bar's goes up to 121.
const Prices fives = [] {
    Prices bars;
    for (const double price : {100.0, 110.0, 120.0, 130.0}) bars.insert(bars.end(), 5, {price, price, price, price});
    bars[11][1] = 121;
    return bars;
}();

// Bar 2 goes from 120 to 121, down to 109 and up to 118. In `falls` it goes from 120 to 121, down
// to 119 and back to 120, and bar 3 from 115 to 116, down to 90 and up to 100.
const std::vector<Scene> scenes{
    // Between two ticks. The way decides who has its turn first.
    {"a limit between two ticks", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Limit{120.6}));
    }, "1 a 0/3@110, 2 own 1/0@120.6, holds 2, 1 a 110>120.6 own 2=10.6"},
    {"a stop between two ticks", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Stop{115.4}));
    }, "1 a 0/3@110, 2 own 1/0@115.4, holds 2, 1 a 110>115.4 own 2=5.4"},
    {"a stop-limit between two ticks", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, StopLimit{115.4, 117.3}));
    }, "1 a 0/3@110, 2 own 1/0@117.3, holds 2, 1 a 110>117.3 own 2=7.3"},
    // Its best price is 121.
    {"a trail whose stop lies between two ticks", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Trail{2.5, 120.6}));
    }, "1 a 0/3@110, 2 own 1/0@118.5, holds 2, 1 a 110>118.5 own 2=8.5"},
    {"two limits between the same ticks", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("far", Host::reduce(1, Limit{120.4})); h.send("near", Host::reduce(1, Limit{120.2})); }
    }, "1 a 0/3@110, 2 near 1/0@120.2, 2 far 1/0@120.4, holds 1, 1 a 110>120.2 near 2=10.2, "
       "1 a 110>120.4 far 2=10.4"},
    {"a limit between two ticks, then the script's", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.leave("x", "a", 121, none); h.send("own", Host::reduce(1, Limit{120.4})); }
    }, "1 a 0/3@110, 2 own 1/0@120.4, 2 x 2/0@121, holds 0, 1 a 110>120.4 own 2=10.4, 2 a 110>121 x 2=22"},
    {"a stop between two ticks, then the script's", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.leave("x", "a", none, 115); h.send("own", Host::reduce(1, Stop{115.6})); }
    }, "1 a 0/3@110, 2 own 1/0@115.6, 2 x 2/0@115, holds 0, 1 a 110>115.6 own 2=5.6, 2 a 110>115 x 2=10"},
    // What the host sends when it hears of such a fill waits on the way from there.
    {"a limit, sent at a fill between two ticks", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Limit{120.6}));
    }, "1 a 0/3@110, 2 own 1/0@120.6, 2 next 1/0@121, holds 1, 1 a 110>120.6 own 2=10.6, 1 a 110>121 next 2=11",
     [](Host& h, const std::string& filled) {
        if (filled == "own") h.send("next", Host::reduce(1, Limit{121}));
    }},
    {"a stop, sent at a fill between two ticks", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Limit{120.6}));
    }, "1 a 0/3@110, 2 own 1/0@120.6, 2 next 1/0@120.2, holds 1, 1 a 110>120.6 own 2=10.6, "
       "1 a 110>120.2 next 2=10.2", [](Host& h, const std::string& filled) {
        if (filled == "own") h.send("next", Host::reduce(1, Stop{120.2}));
    }},
    // The level is a tick here, and to its last digit another number than the tick has.
    {"a limit on a tick of a tenth", tenths, around, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar == 1) h.send("own", Host::reduce(1, Limit{100.1}));
    }, "1 a 0/-3@100.2, 2 own 1/0@100.1, holds -2, -1 a 100.2>100.1 own 2=0.1"},
    {"a stop on a tick of a tenth", tenths, around, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Stop{100.1}));
    }, "1 a 0/3@100.2, 2 own 1/0@100.1, holds 2, 1 a 100.2>100.1 own 2=-0.1"},

    // The turn waits at a price of its own. It closes what is there by then.
    {"a limit of the host, then a turn of the script at a stop", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("t", -2, none, 115); h.send("own", Host::reduce(1, Limit{121})); }
    }, "1 a 0/3@110, 2 own 1/0@121, 2 t 2/-2@115, holds -2, 1 a 110>121 own 2=11, 2 a 110>115 t 2=10"},

    // One price for both, and the script has sent its order first.
    {"the script's limit, then the host's at its price", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.leave("x", "a", 121, none); h.send("own", Host::reduce(1, Limit{121})); }
    }, "1 a 0/3@110, 2 x 3/0@121, own gone, holds 0, 3 a 110>121 x 2=33"},
    {"the script's stop, then the host's at its price", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.leave("x", "a", none, 115); h.send("own", Host::reduce(1, Stop{115})); }
    }, "1 a 0/3@110, 2 x 3/0@115, own gone, holds 0, 3 a 110>115 x 2=15"},
    {"the script buys at a limit, then the host sells at a stop there", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("b", 2, 115); h.send("own", Host::reduce(1, Stop{115})); }
    }, "1 a 0/3@110, 2 b 0/2@115, 2 own 1/0@115, holds 4, 1 a 110>115 own 2=5"},
    {"the script buys at a stop, then the host sells at a limit there", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("b", 2, none, 121); h.send("own", Host::reduce(1, Limit{121})); }
    }, "1 a 0/3@110, 2 b 0/2@121, 2 own 1/0@121, holds 4, 1 a 110>121 own 2=11"},
    {"a turn of the script at a stop, then the host's stop there", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("t", -2, none, 115); h.send("own", Host::reduce(1, Stop{115})); }
    }, "1 a 0/3@110, 2 t 3/-2@115, own gone, holds -2, 3 a 110>115 t 2=15"},

    // An order that is replaced goes behind the others, also when it keeps its handle.
    {"a limit gets another price", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1, Limit{131})); h.resend("own", Host::reduce(2, Limit{121})); }
    }, "1 a 0/3@110, 2 own 2/0@121, holds 1, 2 a 110>121 own 2=22"},
    {"a limit gets another price and keeps its handle", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1, Limit{131}));
                        h.resend("own", Host::reduce(2, Limit{120.6}), {false, true}); }
    }, "1 a 0/3@110, 2 own 2/0@120.6, holds 1, 2 a 110>120.6 own 2=21.2"},
    {"the first of two at one price replaced", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("one", Host::reduce(1, Limit{121})); h.send("two", Host::reduce(1, Limit{121}));
                        h.resend("one", Host::reduce(1, Limit{121})); }
    }, "1 a 0/3@110, 2 two 1/0@121, 2 one 1/0@121, holds 1, 1 a 110>121 two 2=11, 1 a 110>121 one 2=11"},
    {"the first of two at one price replaced under its handle", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("one", Host::reduce(1, Limit{121})); h.send("two", Host::reduce(1, Limit{121}));
                        h.resend("one", Host::reduce(1, Limit{121}), {false, true}); }
    }, "1 a 0/3@110, 2 two 1/0@121, 2 one 1/0@121, holds 1, 1 a 110>121 two 2=11, 1 a 110>121 one 2=11"},
    {"at market, replaced behind a turn of the script", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1)); h.enter("t", -2); h.resend("own", Host::reduce(1)); }
    }, "1 a 0/3@110, 2 t 3/-2@120, 2 own 1/0@120, holds -1, 3 a 110>120 t 2=30, -1 t 120>120 own 2=0"},

    // A stop-limit whose limit lies above its stop waits for the way back. Below it the limit is
    // reached with the stop.
    {"a stop-limit", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, StopLimit{115, 117}));
    }, "1 a 0/3@110, 2 own 1/0@117, holds 2, 1 a 110>117 own 2=7"},
    {"a stop-limit whose limit lies below", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, StopLimit{115, 112}));
    }, "1 a 0/3@110, 2 own 1/0@115, holds 2, 1 a 110>115 own 2=5"},
    {"a stop that the open jumps over", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar == 1) h.send("own", Host::reduce(1, Stop{115}));
    }, "1 a 0/-3@110, 2 own 1/0@120, holds -2, -1 a 110>120 own 2=-10"},
    {"a limit that the open jumps over", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Limit{115}));
    }, "1 a 0/3@110, 2 own 1/0@120, holds 2, 1 a 110>120 own 2=10"},
    // Only an order at market trades on the close at which it is sent.
    {"a limit that the close has reached waits for the next open", on_close, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Limit{105}));
    }, "0 a 0/3@100, 2 own 1/0@120, holds 2, 1 a 100>120 own 2=20"},

    // The best price of these is 121.
    {"a trail without a start", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Trail{4, std::nullopt}));
    }, "1 a 0/3@110, 2 own 1/0@117, holds 2, 1 a 110>117 own 2=7"},
    {"a trail with a start", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Trail{4, 121.0}));
    }, "1 a 0/3@110, 2 own 1/0@117, holds 2, 1 a 110>117 own 2=7"},
    {"a trail in ticks", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Trail{0, 121.0, no::TrailTicks{4}}));
    }, "1 a 0/3@110, 2 own 1/0@117, holds 2, 1 a 110>117 own 2=7"},
    // Its stop is its best price. It sells where the way turns.
    {"a trail without a distance", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Trail{0, 118.0}));
    }, "1 a 0/3@110, 2 own 1/0@121, holds 2, 1 a 110>121 own 2=11"},
    // It is sent at 120. The price of its call is not its best one, and starts none.
    {"a trail follows from the next price", fifo, falls, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 2) h.send("own", Host::reduce(1, Trail{4, std::nullopt}));
    }, "1 a 0/3@110, 3 own 1/0@112, holds 2, 1 a 110>112 own 3=2"},
    {"a trail whose start only the price of its call has reached", fifo, falls, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 2) h.send("own", Host::reduce(1, Trail{4, 118.0}));
    }, "1 a 0/3@110, holds 3"},
    {"a trail replaced that keeps its best price", fifo, falls, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Trail{8, 121.0}));
        if (bar == 2) h.resend("own", Host::reduce(1, Trail{7, 121.0}), {true});
    }, "1 a 0/3@110, 3 own 1/0@114, holds 2, 1 a 110>114 own 3=4"},
    {"a trail replaced that starts anew", fifo, falls, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Trail{8, 121.0}));
        if (bar == 2) h.resend("own", Host::reduce(1, Trail{7, 121.0}));
    }, "1 a 0/3@110, holds 3"},

    // Two ticks of slippage go against each order. A limit has them too, as far as its level.
    {"at market with slippage", slips, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1));
    }, "1 a 0/3@112, 2 own 1/0@118, holds 2, 1 a 112>118 own 2=6"},
    {"at once with slippage", slips, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1)); h.at_once("own"); }
    }, "1 a 0/3@112, 1 own 1/0@106, holds 2, 1 a 112>106 own 1=-6"},
    {"a stop with slippage", slips, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Stop{115.4}));
    }, "1 a 0/3@112, 2 own 1/0@113.4, holds 2, 1 a 112>113.4 own 2=1.4"},
    {"a limit with slippage", slips, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Limit{120.6}));
    }, "1 a 0/3@112, 2 own 1/0@120.6, holds 2, 1 a 112>120.6 own 2=8.6"},
    {"a limit with slippage that the open jumps over", slips, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Limit{115}));
    }, "1 a 0/3@112, 2 own 1/0@118, holds 2, 1 a 112>118 own 2=6"},
    // A limit that a price has to pass by a tick. The open is 0.4 beyond the first.
    {"a limit that has to be passed", one_tick_through, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1, Limit{119.6})); h.send("far", Host::reduce(1, Limit{120.6})); }
        if (bar == 2) h.list();
    }, "1 a 0/3@110, 2 own 1/0@119.6, lists far, 3 far 1/0@130, holds 1, 1 a 110>119.6 own 2=9.6, "
       "1 a 110>130 far 3=20"},
    // Behind its stop it needs no such tick: 118 is where bar 2 ends.
    {"a stop-limit whose limit has not to be passed", one_tick_through, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, StopLimit{115, 118}));
    }, "1 a 0/3@110, 2 own 1/0@118, holds 2, 1 a 110>118 own 2=8"},
    // Nor on a chart with smaller bars.
    {"a limit that smaller bars only touch", one_tick_through_in_fives, fives, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, Limit{121}));
    }, "1 a 0/3@110, 2 own 1/0@121, holds 2, 1 a 110>121 own 2=11"},

    {"half of what is left at a limit", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 4);
        if (bar == 1) { h.send("own", Host::part(0.5, Limit{121})); h.strategy_close("a", "", 2); }
    }, "1 a 0/4@110, 2 close 2/0@120, 2 own 1/0@121, holds 1, 2 a 110>120 close 2=20, 1 a 110>121 own 2=11"},
    {"half of three units", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::part(0.5));
    }, "1 a 0/3@110, 2 own 1/0@120, holds 2, 1 a 110>120 own 2=10"},
    {"one unit and a half", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1.5));
    }, "1 a 0/3@110, own rejected, holds 3"},

    // Two orders of one cohort leave each other alone. One of another cohort goes, or loses what
    // the first has traded.
    {"a target and a stop of one cohort", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("take", Host::in_group(Host::reduce(1, Limit{120.6}), 1));
                        h.send("stop", Host::in_group(Host::reduce(3, Stop{115.4}), 1)); }
    }, "1 a 0/3@110, 2 take 1/0@120.6, 2 stop 2/0@115.4, holds 0, 1 a 110>120.6 take 2=10.6, "
       "2 a 110>115.4 stop 2=10.8"},
    {"a target and a stop of two cohorts", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("take", Host::in_group(Host::reduce(1, Limit{121}), 1));
                        h.send("stop", Host::in_group(Host::reduce(3, Stop{115}), 2)); }
    }, "1 a 0/3@110, 2 take 1/0@121, stop out of its group, holds 2, 1 a 110>121 take 2=11"},
    {"a stop that gets another price stays in its group", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("take", Host::in_group(Host::reduce(1, Limit{121}), 1));
                        h.send("stop", Host::in_group(Host::reduce(3, Stop{113}), 2));
                        h.resend("stop", Host::in_group(Host::reduce(3, Stop{115}), 2), {false, true}); }
    }, "1 a 0/3@110, 2 take 1/0@121, stop out of its group, holds 2, 1 a 110>121 take 2=11"},
    {"a target that lowers the stop of another cohort", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 4);
        if (bar == 1) { h.send("take", Host::in_group(Host::reduce(1, Limit{121}), 1, no::GroupEffect::Reduce));
                        h.send("stop", Host::in_group(Host::reduce(3, Stop{115}), 2, no::GroupEffect::Reduce)); }
    }, "1 a 0/4@110, 2 take 1/0@121, 2 stop 2/0@115, holds 1, 1 a 110>121 take 2=11, 2 a 110>115 stop 2=10"},
    // Both stops are met on the way down. The one that loses units goes on waiting for its limit.
    {"a stop-limit lowered between its stop and its limit", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 4);
        if (bar == 1) { h.send("one", Host::in_group(Host::reduce(1, StopLimit{114, 116}), 1, no::GroupEffect::Reduce));
                        h.send("two", Host::in_group(Host::reduce(3, StopLimit{115, 117}), 2, no::GroupEffect::Reduce)); }
    }, "1 a 0/4@110, 2 one 1/0@116, 2 two 2/0@117, holds 1, 1 a 110>116 one 2=6, 2 a 110>117 two 2=14"},
    {"two cohorts at market", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("one", Host::in_group(Host::reduce(1), 1));
                        h.send("two", Host::in_group(Host::reduce(1), 2)); }
    }, "1 a 0/3@110, 2 one 1/0@120, two out of its group, holds 2, 1 a 110>120 one 2=10"},
    {"two cohorts at market with a turn of the script between", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("one", Host::in_group(Host::reduce(1), 1)); h.enter("t", -2);
                        h.send("two", Host::in_group(Host::reduce(1), 2)); }
    }, "1 a 0/3@110, 2 one 1/0@120, 2 t 2/-2@120, two out of its group, holds -2, 1 a 110>120 one 2=10, "
       "2 a 110>120 t 2=20"},
};
}  // namespace

int main() { return play(scenes); }
