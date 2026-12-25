// SPDX-License-Identifier: Apache-2.0
// Native orders that wait for an order of the script, and those that a host sends when it hears of
// a fill. When do they have their first turn, at which price, and when do they end without one?
// The test uses only calls that version 1.16.0 already had, and each expected line is what that
// version answers.
#include "host_order_scenes.hpp"

#include <stdexcept>

namespace {
using namespace host_order_scenes;
using no::Limit;
using no::Stop;
using no::StopLimit;
using no::Trail;

constexpr Setup every_point{false, false, false, 0, 0, 1, true};
constexpr Setup trades{false, false, false, 0, 0, 1, false, false, true};
constexpr Setup in_fives_after_fills{false, false, true, 0, 0, 1, false, true};
constexpr Setup a_tick_more{false, false, false, 0, 1}; // than its level is what each limit needs
// Five smaller bars for each bar of the chart. Each one opens 1 above the last one, goes up by 3 and
// down to 5 below its open, and ends 1 above it.
const Prices climb = [] {
    Prices bars;
    for (int i = 0; i < 20; ++i) bars.push_back({100.0 + i, 103.0 + i, 95.0 + i, 101.0 + i});
    return bars;
}();
// Bar 1 opens at its high.
const Prices from_the_high{{100, 100, 100, 100}, {110, 110, 104, 108}, {120, 121, 109, 118}};
// Bar 1 ends on its way up from 104.
const Prices up_to_111{{100, 100, 100, 100}, {110, 112, 104, 111}, {120, 121, 109, 118}};
void sells_at_107(Host& h, int bar) {
    if (bar == 0) h.enter("a", -3, 107, 105);
}
// The tick is 1. So each price of these two bars is 110 for a script's order.
const Prices one_tick{{100, 100, 100, 100}, {110.1, 110.4, 109.7, 110.2}, {110.3, 110.4, 109.6, 110}};
// The highest price of bar 1 is 111 for it, and that of bar 2 is 112.
const Prices between_ticks{{100, 100, 100, 100}, {110, 111.4, 110, 110}, {110, 111.7, 110, 110}, {112, 112, 112, 112}};
// The lowest price of bar 2 is 109 for it.
const Prices down_to_109_4{{100, 100, 100, 100}, {110, 112, 104, 108}, {120, 121, 109.4, 118}};
// Bar 1 ends at its low.
const Prices down_to_104{{100, 100, 100, 100}, {110, 112, 104, 104}, {120, 121, 109, 118}};
// The host closes one at this limit when it hears of `a`, and one more there when it hears of that.
void one_behind_the_other(Host& h, const std::string& filled, double limit) {
    if (filled == "a") h.send("one", Host::reduce(1, Limit{limit}));
    if (filled == "one") h.send("two", Host::reduce(1, Limit{limit}));
}
// The host closes one at each of these when it hears of `a`.
std::function<void(Host&, const std::string&)> closes_at(no::Trigger one, std::optional<no::Trigger> two = {}) {
    return [one, two](Host& h, const std::string& filled) {
        if (filled != "a") return;
        h.send("one", Host::reduce(1, one));
        if (two) h.send("two", Host::reduce(1, *two));
    };
}
// The host closes all with a trail without a distance when it hears of `a`, and sells or buys one at a stop.
std::function<void(Host&, const std::string&)> trail_and_stop(double level) {
    return [level](Host& h, const std::string& filled) {
        if (filled != "a") return;
        h.send("one", Host::flatten(Trail{0, std::nullopt}));
        h.send("two", Host::reduce(1, Stop{level}));
    };
}

const std::vector<Scene> scenes{
    // The script's order trades at an open. What waits for it can trade at the same price.
    {"at market", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::reduce(2))); }
    }, "1 a 0/3@110, 1 own 2/0@110, holds 1, 2 a 110>110 own 1=0"},
    {"a limit that is reached", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::reduce(2, Limit{105}))); }
    }, "1 a 0/3@110, 1 own 2/0@110, holds 1, 2 a 110>110 own 1=0"},
    {"a stop that is reached", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::reduce(2, Stop{111}))); }
    }, "1 a 0/3@110, 1 own 2/0@110, holds 1, 2 a 110>110 own 1=0"},
    // The way to the high begins at the open, too. There it is an order like any other.
    {"a limit behind the open", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.behind("a", Host::reduce(2, Limit{105}))); }
    }, "1 a 0/3@110, 1 own 2/0@110, holds 1, 2 a 110>110 own 1=0"},
    {"a stop behind the open", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.behind("a", Host::reduce(2, Stop{111}))); }
    }, "1 a 0/3@110, 1 own 2/0@110, holds 1, 2 a 110>110 own 1=0"},
    {"a stop on the way", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::reduce(2, Stop{107}))); }
    }, "1 a 0/3@110, 1 own 2/0@107, holds 1, 2 a 110>107 own 1=-6"},
    // It follows from the open to 112.
    {"a trail", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::reduce(2, Trail{4, std::nullopt}))); }
    }, "1 a 0/3@110, 1 own 2/0@108, holds 1, 2 a 110>108 own 1=-4"},
    // The stop is met on the way down to 104, the limit on the way up again.
    {"a stop-limit", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::reduce(2, StopLimit{106, 107}))); }
    }, "1 a 0/3@110, 1 own 2/0@107, holds 1, 2 a 110>107 own 1=-6"},
    {"at the close where it is sent", on_close, steps, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::reduce(2))); }
    }, "0 a 0/3@100, 0 own 2/0@100, holds 1, 2 a 100>100 own 0=0"},

    // The script's order trades at 106, on the way from 112 down to 104. An order at market waits
    // for the next open. One at a price has the rest of the way.
    {"at market behind a limit", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 106); h.send("own", h.after("a", Host::reduce(2))); }
    }, "1 a 0/3@106, 2 own 2/0@120, holds 1, 2 a 106>120 own 2=28"},
    {"a limit on the way back", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 106); h.send("own", h.after("a", Host::reduce(2, Limit{107}))); }
    }, "1 a 0/3@106, 1 own 2/0@107, holds 1, 2 a 106>107 own 1=2"},
    {"a stop farther on", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 106); h.send("own", h.after("a", Host::reduce(2, Stop{105}))); }
    }, "1 a 0/3@106, 1 own 2/0@105, holds 1, 2 a 106>105 own 1=-2"},
    {"a stop at that price", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 106); h.send("own", h.after("a", Host::reduce(2, Stop{106}))); }
    }, "1 a 0/3@106, 1 own 2/0@106, holds 1, 2 a 106>106 own 1=0"},
    // It starts at 107 on the way back and follows into the next bar, up to 121.
    {"a trail with a start", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 106); h.send("own", h.after("a", Host::reduce(2, Trail{2, 107.0}))); }
    }, "1 a 0/3@106, 2 own 2/0@119, holds 1, 2 a 106>119 own 2=26"},
    // Without a sight of 106 it trades where the way comes to its price, or else where the next
    // way begins.
    {"a limit behind that price", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 106); h.send("own", h.behind("a", Host::reduce(2, Limit{105}))); }
    }, "1 a 0/3@106, 1 own 2/0@105, holds 1, 2 a 106>105 own 1=-2"},
    {"a stop behind that price", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 106); h.send("own", h.behind("a", Host::reduce(2, Stop{107}))); }
    }, "1 a 0/3@106, 1 own 2/0@104, holds 1, 2 a 106>104 own 1=-4"},
    // The entry sells at 107 on the way from 104 up to 108. The trail begins there, and the way leaves
    // its best price at once.
    {"a trail without a distance on the way back", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", -3, 107, 105);
                        h.send("own", h.after("a", Host::reduce(1, Trail{0, std::nullopt}))); }
    }, "1 a 0/-3@107, 1 own 1/0@107, holds -2, -1 a 107>107 own 1=0"},
    // Behind the first bar each price is a trade, on bar 1 the trades 110, 112, 104 and 108. The one at
    // 112 is the first that the child sees.
    {"a limit behind the trade of its entry", trades, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.behind("a", Host::reduce(1, Limit{111}))); }
    }, "1 a 0/3@110, 1 own 1/0@112, holds 2, 1 a 110>112 own 1=2"},

    // The same for what the host sends when it hears of that fill.
    {"at market when it hears of it", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3, 106);
    }, "1 a 0/3@106, 2 own 1/0@120, holds 2, 1 a 106>120 own 2=14",
     [](Host& h, const std::string& filled) { if (filled == "a") h.send("own", Host::reduce(1)); }},
    {"a limit on the way back when it hears of it", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3, 106);
    }, "1 a 0/3@106, 1 own 1/0@107, holds 2, 1 a 106>107 own 1=1",
     [](Host& h, const std::string& filled) { if (filled == "a") h.send("own", Host::reduce(1, Limit{107})); }},
    {"a stop farther on when it hears of it", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3, 106);
    }, "1 a 0/3@106, 1 own 1/0@105, holds 2, 1 a 106>105 own 1=-1",
     [](Host& h, const std::string& filled) { if (filled == "a") h.send("own", Host::reduce(1, Stop{105})); }},
    {"a limit that is reached when it hears of it", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3, 106);
    }, "1 a 0/3@106, 1 own 1/0@105, holds 2, 1 a 106>105 own 1=-1",
     [](Host& h, const std::string& filled) { if (filled == "a") h.send("own", Host::reduce(1, Limit{105})); }},
    {"a stop that is reached when it hears of it", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3, 106);
    }, "1 a 0/3@106, 1 own 1/0@104, holds 2, 1 a 106>104 own 1=-2",
     [](Host& h, const std::string& filled) { if (filled == "a") h.send("own", Host::reduce(1, Stop{107})); }},
    // The halt for another order on that way is none for it.
    {"the same with an order of the script behind it", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 106); h.enter("b", 1, 105); }
    }, "1 a 0/3@106, 1 b 0/1@105, 1 own 1/0@104, holds 3, 1 a 106>104 own 1=-2",
     [](Host& h, const std::string& filled) { if (filled == "a") h.send("own", Host::reduce(1, Stop{107})); }},
    {"a limit that is reached, sent at an open", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
    }, "1 a 0/3@110, 1 own 1/0@110, holds 2, 1 a 110>110 own 1=0",
     [](Host& h, const std::string& filled) { if (filled == "a") h.send("own", Host::reduce(1, Limit{105})); }},
    {"a stop that is reached, sent at an open", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
    }, "1 a 0/3@110, 1 own 1/0@110, holds 2, 1 a 110>110 own 1=0",
     [](Host& h, const std::string& filled) { if (filled == "a") h.send("own", Host::reduce(1, Stop{111})); }},
    // With orders on the close it hears of a trade at once ahead of the round there.
    {"at market when it hears of a trade at once in the closing calculation", on_close, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("one", Host::reduce(1)); h.at_once("one"); }
    }, "0 a 0/3@100, 1 one 1/0@110, 1 own 1/0@110, holds 1, 1 a 100>110 one 1=10, 1 a 100>110 own 1=10",
     [](Host& h, const std::string& filled) { if (filled == "one") h.send("own", Host::reduce(1)); }},
    // This one is met where the way comes to 105, and it pays its own price.
    {"a limit farther on that needs a tick more, when it hears of it", a_tick_more, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3, none, 107);
    }, "1 a 0/-3@107, 1 own 1/0@106, holds -2, -1 a 107>106 own 1=1",
     [](Host& h, const std::string& filled) { if (filled == "a") h.send("own", Host::reduce(1, Limit{106})); }},
    // On a way back it has its turn only where that way ends. The way up from 107 ends at 111. That is a tick ahead of the
    // first one, and the price that the second one needs is on the way.
    {"a limit that needs a tick more, on a way back that ends there", a_tick_more, up_to_111, sells_at_107,
     "1 a 0/-3@107, 1 own 1/0@112, holds -2, -1 a 107>112 own 1=-5",
     [](Host& h, const std::string& filled) { if (filled == "a") h.send("own", Host::reduce(1, Limit{112})); }},
    {"the same on a way back that goes on", a_tick_more, up_to_111, sells_at_107,
     "1 a 0/-3@107, 2 own 1/0@111, holds -2, -1 a 107>111 own 2=-4",
     [](Host& h, const std::string& filled) { if (filled == "a") h.send("own", Host::reduce(1, Limit{111})); }},
    // Such a trail trades as the way leaves its price. It was sent first, so it has its turn ahead of a stop that is
    // reached there, too. At the high the stop has got its lots before the way goes on.
    {"a trail without a distance, then a stop, both at an open", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
    }, "1 a 0/-3@110, 1 one 3/0@110, two nothing, holds 0, -3 a 110>110 one 1=0", trail_and_stop(105)},
    {"the same at the high", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3, none, 112);
    }, "1 a 0/3@112, 1 one 3/0@112, two gone, holds 0, 3 a 112>112 one 1=0", trail_and_stop(115)},
    // The host's order counts in no ticks. It trades at its own price, also where all of the way is one tick for the
    // script's orders, and the nearer one comes first.
    {"two limits on a way inside one tick", fifo, one_tick, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
    }, "1 a 0/3@110, 1 two 1/0@110.2, 1 one 1/0@110.3, holds 1, 1 a 110>110.2 two 1=0.2, 1 a 110>110.3 one 1=0.3",
     closes_at(Limit{110.3}, Limit{110.2})},
    {"two stops there, the nearer one at the tick", fifo, one_tick, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
    }, "1 a 0/3@110, 1 two 1/0@110, 1 one 1/0@109.8, holds 1, 1 a 110>110 two 1=0, 1 a 110>109.8 one 1=-0.2",
     closes_at(Stop{109.8}, Stop{110})},
    {"a trail there", fifo, one_tick, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
    }, "1 a 0/3@110, 1 one 1/0@110.2, holds 2, 1 a 110>110.2 one 1=0.2", closes_at(Trail{0.2, std::nullopt})},
    {"a stop at the tick in which the way ends", fifo, between_ticks, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
    }, "1 a 0/-3@110, 1 one 1/0@111, holds -2, -1 a 110>111 one 1=-1", closes_at(Stop{111})},
    // The way goes up to 111.7. That is the tick of 112, but this price it doesn't reach.
    {"a limit in that tick behind the end of the way", fifo, between_ticks, [](Host& h, int bar) {
        if (bar == 1) h.enter("a", 3, none, 111);
    }, "2 a 0/3@111, 3 one 1/0@112, holds 2, 1 a 111>112 one 3=1", closes_at(Limit{111.8})},
    // Where the way ends in a tick, both have their turns in one round, the script's first here.
    {"a stop where the way ends, behind one of the script at that tick", fifo, down_to_109_4, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar != 1) return;
        h.names.insert("s");
        h.strategy_order("s", false, 1, none, 109);
        h.send("one", Host::reduce(1, Stop{109.4}));
    }, "1 a 0/3@110, 2 s 1/0@109, 2 one 1/0@109.4, holds 1, 1 a 110>109 s 2=-1, 1 a 110>109.4 one 2=-0.6"},
    // An order that is sent on the way trades where the way comes to its price behind that. From the low to the close
    // there is no way here, so `two` waits for the next open.
    {"a limit sent at its own price where a way without a length begins", fifo, down_to_104, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3, 104);
    }, "1 a 0/3@104, 1 one 1/0@104, 2 two 1/0@120, holds 1, 1 a 104>104 one 1=0, 1 a 104>120 two 2=16",
     [](Host& h, const std::string& filled) { one_behind_the_other(h, filled, 104); }},
    // The account looks at the open, where the trail starts. That is no turn for `two`. The next way begins at 112.
    {"a limit sent at its own price at an open where a trail starts", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
    }, "1 a 0/3@110, 1 one 1/0@110, 1 two 1/0@112, 1 trail 1/0@107, holds 0, 1 a 110>110 one 1=0, "
       "1 a 110>112 two 1=2, 1 a 110>107 trail 1=-3",
     [](Host& h, const std::string& filled) {
        if (filled == "a") h.send("trail", Host::reduce(1, Trail{5, 110.0}));
        one_behind_the_other(h, filled, 110);
    }},

    // The host sends it where the script calculates, behind the fill or at each price of a bar. It
    // has the rest of that bar.
    {"a limit on the way back, sent in the calculation behind the fill", after_fills, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3, 106);
        if (bar == 1 && !h.sent.count("own")) h.send("own", Host::reduce(1, Limit{107}));
    }, "1 a 0/3@106, 1 own 1/0@107, holds 2, 1 a 106>107 own 1=1"},
    {"a stop farther on, sent in the calculation at the open", every_point, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3, none, 110);
        if (bar == 1 && !h.sent.count("own")) h.send("own", Host::reduce(1, Stop{107}));
    }, "1 a 0/3@110, 1 own 1/0@107, holds 2, 1 a 110>107 own 1=-3"},
    {"a stop, sent in the calculation behind a fill at the open", after_fills, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1 && !h.sent.count("own")) h.send("own", Host::reduce(1, Stop{107}));
    }, "1 a 0/3@110, 1 own 1/0@107, holds 2, 1 a 110>107 own 1=-3"},
    {"a limit, sent in the calculation behind a fill in a smaller bar", in_fives_after_fills, climb,
     [](Host& h, int bar) {
        if (bar == 1) h.enter("a", 3);
        if (bar == 2 && !h.sent.count("own")) h.send("own", Host::reduce(1, Limit{112}));
    }, "2 a 0/3@110, 2 own 1/0@112, holds 2, 1 a 110>112 own 2=2"},
    // Where the script calculates at each price of a bar, the next of them is one for an order at market.
    {"at market, sent in the calculation at the open", every_point, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3, none, 110);
        if (bar == 1 && !h.sent.count("own")) h.send("own", Host::reduce(1));
    }, "1 a 0/3@110, 1 own 1/0@112, holds 2, 1 a 110>112 own 1=2"},
    // The host reads the price at which the script stands, and an order that it trades at once has that
    // price, not the one at which the bar will end.
    {"the price at each calculation of a bar", every_point, paths, [](Host& h, int bar) {
        if (bar == 1) h.note("stands at ", h.current_execution_point()->price);
    }, "stands at 110, stands at 112, stands at 104, stands at 108, holds 0"},
    {"at once, in the calculation at the open", every_point, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3, none, 110);
        if (bar == 1 && !h.sent.count("own")) { h.send("own", Host::reduce(1)); h.at_once("own"); }
    }, "1 a 0/3@110, 1 own 1/0@110, holds 2, 1 a 110>110 own 1=0"},
    {"at once, in the calculation behind a fill at the open", after_fills, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1 && !h.sent.count("own")) { h.send("own", Host::reduce(1)); h.at_once("own"); }
    }, "1 a 0/3@110, 1 own 1/0@110, holds 2, 1 a 110>110 own 1=0"},
    // It hears of that trade before the way goes on, so its stop guards the rest of this bar.
    {"a stop, sent when it hears of a trade at once at the open", every_point, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3, none, 110);
        if (bar == 1 && !h.sent.count("own")) { h.send("own", Host::reduce(1)); h.at_once("own"); }
    }, "1 a 0/3@110, 1 own 1/0@110, 1 two 1/0@106, holds 1, 1 a 110>110 own 1=0, 1 a 110>106 two 1=-4",
     [](Host& h, const std::string& filled) { if (filled == "own") h.send("two", Host::reduce(1, Stop{106})); }},
    {"a stop, sent when it hears of a trade at once behind a fill", after_fills, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1 && !h.sent.count("own")) { h.send("own", Host::reduce(1)); h.at_once("own"); }
    }, "1 a 0/3@110, 1 own 1/0@110, 1 two 1/0@106, holds 1, 1 a 110>110 own 1=0, 1 a 110>106 two 1=-4",
     [](Host& h, const std::string& filled) { if (filled == "own") h.send("two", Host::reduce(1, Stop{106})); }},
    // Only an order of the same calculation can trade at once. This one waits for the next open.
    {"at once, an order from the calculation before", after_fills, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.enter("b", 1, 106); }
        if (bar == 1 && !h.sent.count("own")) h.send("own", Host::reduce(1));
        else if (bar == 1) h.at_once("own");
    }, "1 a 0/3@110, 1 b 0/1@106, own not executed, own not executed, 2 own 1/0@120, holds 3, "
       "1 a 110>120 own 2=10"},
    // Behind a word to stop, a trade at once ends the run, also if the program catches the error. The rest of
    // the bar then has no calculation and no trade. Neither order has news for the host before the script
    // would calculate at the high: both have a side of their own, and their prices lie farther on.
    {"at once, behind a word to stop", every_point, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3, none, 110);
        if (bar != 1) return;
        h.note("calculates");
        h.send("own", Host::order(no::Transact{-1}, Stop{90}));
        h.send("two", Host::order(no::Transact{-1}, Stop{107}));
        h.request_abort();
        try { h.at_once("own"); } catch (const std::runtime_error&) { h.note("stopped"); }
    }, "1 a 0/3@110, calculates, stopped, holds 3"},
    // What the script has closed at once before that stands. The host doesn't hear of it any more.
    {"at once, behind an immediate close and a word to stop", after_fills, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar != 1) return;
        h.note("calculates");
        h.strategy_close("a", "", 1, none, true);
        h.send("own", Host::reduce(1));
        h.request_abort();
        try { h.at_once("own"); } catch (const std::runtime_error&) { h.note("stopped"); }
    }, "1 a 0/3@110, calculates, stopped, holds 2, 1 a 110>110 close 1=0"},
    // The word alone is heard behind the calculation, not at the end of the bar.
    {"a word to stop", every_point, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3, none, 110);
        if (bar == 1) { h.note("calculates"); h.request_abort(); }
    }, "1 a 0/3@110, calculates, holds 3"},
    // At the low the script calculates as well, so an order at market trades there, right behind its entry.
    {"at market behind a limit at the low", every_point, paths, [](Host& h, int bar) {
        if (bar != 1 || h.sent.count("own")) return;
        h.enter("a", 3, 104);
        h.send("own", h.after("a", Host::reduce(1)));
    }, "1 a 0/3@104, 1 own 1/0@104, holds 2, 1 a 104>104 own 1=0"},
    {"at market behind a limit at the low, without a sight of that price", every_point, paths, [](Host& h, int bar) {
        if (bar != 1 || h.sent.count("own")) return;
        h.enter("a", 3, 104);
        h.send("own", h.behind("a", Host::reduce(1)));
    }, "1 a 0/3@104, 1 own 1/0@104, holds 2, 1 a 104>104 own 1=0"},
    // The open has reached the entry's limit, so it trades where the way from there begins. That is no price
    // for an order at market, and the bar's close is none either.
    {"at market behind an entry where a way begins", after_fills, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("x", 1);
        if (bar != 1 || h.sent.count("own")) return;
        h.enter("a", 3, 110);
        h.send("own", h.after("a", Host::reduce(1)));
    }, "1 x 0/1@110, 1 a 0/3@110, 2 own 1/0@120, holds 3, 1 a 110>120 own 2=10"},
    // The way from the open up to the high has no length here. Both closes belong to the lot of `a` all the
    // same, and the one at market takes it.
    {"two closes, sent at a fill where a way begins", every_point, from_the_high, [](Host& h, int bar) {
        if (bar == 1 && !h.names.count("a")) h.enter("a", 3);
    }, "1 a 0/3@110, 1 two 3/0@110, one gone, holds 0, 3 a 110>110 two 1=0",
     [](Host& h, const std::string& filled) {
        if (filled == "a") { h.send("one", Host::flatten(Stop{90})); h.send("two", Host::flatten()); }
    }},
    // In a run on trades the next one is the first that such an order meets, and a limit has that price
    // also where it is better.
    {"at the next trade, each sent when the host hears of the one before", trades, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
    }, "1 a 0/3@110, 1 one 1/0@112, 1 two 1/0@104, 1 three 1/0@108, holds 0, 1 a 110>112 one 1=2, "
       "1 a 110>104 two 1=-6, 1 a 110>108 three 1=-2", [](Host& h, const std::string& filled) {
        if (filled == "a") h.send("one", Host::reduce(1, Limit{111}));
        if (filled == "one") h.send("two", Host::reduce(1, Stop{106}));
        if (filled == "two") h.send("three", Host::reduce(1, Limit{107}));
    }},
    // The bar ends at its last trade, and its end is no other one. The next trades are 120, 121 and 109.
    {"at market, sent when it hears of a fill at the last trade of a bar", trades, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
    }, "1 a 0/3@110, 1 one 1/0@104, 1 two 1/0@108, 2 three 1/0@120, holds 0, 1 a 110>104 one 1=-6, "
       "1 a 110>108 two 1=-2, 1 a 110>120 three 2=10", [](Host& h, const std::string& filled) {
        if (filled == "a") h.send("one", Host::reduce(1, Stop{104}));
        if (filled == "one") h.send("two", Host::reduce(1, Limit{108}));
        if (filled == "two") h.send("three", Host::reduce(1));
    }},
    {"a stop that is reached, sent at the last trade of a bar", trades, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
    }, "1 a 0/3@110, 1 one 1/0@104, 1 two 1/0@108, 2 three 1/0@109, holds 0, 1 a 110>104 one 1=-6, "
       "1 a 110>108 two 1=-2, 1 a 110>109 three 2=-1", [](Host& h, const std::string& filled) {
        if (filled == "a") h.send("one", Host::reduce(1, Stop{104}));
        if (filled == "one") h.send("two", Host::reduce(1, Limit{108}));
        if (filled == "two") h.send("three", Host::reduce(1, Stop{109}));
    }},
    // A close belongs to the lots that are held where it is sent. The first one takes them all.
    {"two closes, sent at one fill", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 1, 104);
    }, "1 a 0/1@104, 1 one 1/0@104, two gone, holds 0, 1 a 104>104 one 1=0", [](Host& h, const std::string& filled) {
        if (filled == "a") { h.send("one", Host::reduce(1, Stop{104})); h.send("two", Host::reduce(1, Stop{95})); }
    }},
    // Where nothing is held it ends, and never closes what another order opens later on that way.
    {"a close, sent on the way while nothing is held", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 1); h.enter("b", 2, 105); }
    }, "1 a 0/1@110, 1 one 1/0@107, 1 b 0/2@105, late nothing, holds 2, 1 a 110>107 one 1=-3",
     [](Host& h, const std::string& filled) {
        if (filled == "a") h.send("one", Host::reduce(1, Stop{107}));
        if (filled == "one") h.send("late", Host::reduce(1, Limit{107}));
    }},
    // One at market waits for the next price at which the script calculates, so it ends behind the other.
    {"two closes, sent on the way while nothing is held", every_point, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 1, none, 110);
    }, "1 a 0/1@110, 1 one 1/0@107, late nothing, all nothing, holds 0, 1 a 110>107 one 1=-3",
     [](Host& h, const std::string& filled) {
        if (filled == "a") h.send("one", Host::reduce(1, Stop{107}));
        if (filled == "one") { h.send("all", Host::flatten()); h.send("late", Host::reduce(1, Limit{107})); }
    }},

    // What still has its turn at that open is there for the host.
    {"the next order of the open is cancelled", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("one", Host::reduce(1)); h.send("two", Host::reduce(1)); }
    }, "1 a 0/3@110, 2 one 1/0@120, two cancelled, holds 2, 1 a 110>120 one 2=10",
     [](Host& h, const std::string& filled) { if (filled == "one") h.cancel(h.sent["two"]); }},
    {"the script's next order of the open is cancelled by its label", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("one", Host::reduce(1)); h.enter("b", 2); h.send("two", Host::reduce(1)); }
    }, "1 a 0/3@110, 2 one 1/0@120, cancels 1, 2 two 1/0@120, holds 1, 1 a 110>120 one 2=10, "
       "1 a 110>120 two 2=10", [](Host& h, const std::string& filled) {
        if (filled == "one") h.note("cancels ", h.cancel_where("b", NativeRequestField::Label));
    }},
    {"the next order of the open is replaced", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("one", Host::reduce(1)); h.send("two", Host::reduce(1)); }
    }, "1 a 0/3@110, 2 one 1/0@120, 3 two 2/0@130, holds 0, 1 a 110>120 one 2=10, 2 a 110>130 two 3=40",
     [](Host& h, const std::string& filled) { if (filled == "one") h.resend("two", Host::reduce(2)); }},
    {"all of the open is cancelled", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("one", Host::reduce(1)); h.send("two", Host::reduce(1)); h.enter("b", 2); }
    }, "1 a 0/3@110, 2 one 1/0@120, cancels 2, two cancelled, holds 2, 1 a 110>120 one 2=10",
     [](Host& h, const std::string& filled) { if (filled == "one") h.note("cancels ", h.cancel_all()); }},

    // Its place among the others is that of its own call.
    {"sent behind two entries", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.enter("b", 2); h.send("own", h.after("a", Host::reduce(1))); }
    }, "1 a 0/3@110, 1 b 0/2@110, 1 own 1/0@110, holds 4, 1 a 110>110 own 1=0"},
    {"for the second of two entries", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.enter("b", 2); h.send("own", h.after("b", Host::reduce(1))); }
    }, "1 a 0/3@110, 1 b 0/2@110, 1 own 1/0@110, holds 4, 1 b 110>110 own 1=0"},
    {"behind a turn", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("t", -2); h.send("own", h.after("t", Host::reduce(1))); }
    }, "1 a 0/3@110, 2 t 3/-2@120, 2 own 1/0@120, holds -1, 3 a 110>120 t 2=30, -1 t 120>120 own 2=0"},
    {"for all that a turn opens", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) {
            h.enter("t", -2);
            h.send("own", h.after("t", Host::order(no::Reduce{no::OwnerOpenedUnits{}}, Limit{110})));
        }
    }, "1 a 0/3@110, 2 t 3/-2@120, 2 own 2/0@110, holds 0, 3 a 110>120 t 2=30, -2 t 120>110 own 2=20"},
    {"beside an exit of the script", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.leave("x", "a", 121, 100); h.send("own", h.after("a", Host::reduce(1))); }
    }, "1 a 0/3@110, 1 own 1/0@110, 2 x 2/0@121, holds 0, 1 a 110>110 own 1=0, 2 a 110>121 x 2=22"},

    // It closes the lot of its entry, wherever that stands, or with a word all that is held.
    {"more than its entry opens", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("b", 2); h.send("own", h.after("b", Host::reduce(5, Limit{121}))); }
    }, "1 a 0/3@110, 2 b 0/2@120, 2 own 2/0@121, holds 3, 2 b 120>121 own 2=2"},
    {"the second of two lots", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("b", 2); h.send("own", h.after("b", Host::reduce(2, Limit{121}))); }
        if (bar == 3) h.strategy_close_all();
    }, "1 a 0/3@110, 2 b 0/2@120, 2 own 2/0@121, 4 close 3/0@140, holds 0, "
       "2 b 120>121 own 2=2, 3 a 110>140 close 4=90"},
    {"the second of two lots, any", any, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("b", 2); h.send("own", h.after("b", Host::reduce(2, Limit{121}))); }
        if (bar == 3) h.strategy_close_all();
    }, "1 a 0/3@110, 2 b 0/2@120, 2 own 2/0@121, 4 close 3/0@140, holds 0, "
       "2 b 120>121 own 2=2, 3 a 110>140 close 4=90"},
    {"all of its entry", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::flatten(Limit{131}))); }
        if (bar == 1) h.enter("b", 2);
    }, "1 a 0/3@110, 2 b 0/2@120, 3 own 3/0@131, holds 2, 3 a 110>131 own 3=63"},
    {"all that is held", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after_for_all("a", Host::flatten(Limit{131}))); }
        if (bar == 1) h.enter("b", 2);
    }, "1 a 0/3@110, 2 b 0/2@120, 3 own 5/0@131, holds 0, 3 a 110>131 own 3=63, 2 b 120>131 own 3=22"},
    {"four of what is held", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after_for_all("a", Host::reduce(4, Limit{131}))); }
        if (bar == 1) h.enter("b", 2);
    }, "1 a 0/3@110, 2 b 0/2@120, 3 own 4/0@131, holds 1, 3 a 110>131 own 3=63, 1 b 120>131 own 3=11"},

    // Its level can lie so far from the price of its entry.
    {"a limit 11 above the entry", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::from_fill(Host::reduce(2, Limit{}), 11))); }
    }, "1 a 0/3@110, 2 own 2/0@121, holds 1, 2 a 110>121 own 2=22"},
    {"a stop 5 ticks below the entry", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::from_fill(Host::reduce(2, Stop{}), -5, true))); }
    }, "1 a 0/3@110, 1 own 2/0@105, holds 1, 2 a 110>105 own 1=-10"},
    {"a limit on the tick above 120.6", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) {
            h.enter("a", 3);
            h.send("own", h.after("a", Host::from_fill(Host::reduce(2, Limit{}), 10.6, false,
                                                       no::NativeAnchorRounding::Directional)));
        }
    }, "1 a 0/3@110, 2 own 2/0@121, holds 1, 2 a 110>121 own 2=22"},
    {"a trail that starts 11 above the entry", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::from_fill(Host::reduce(2, Trail{4, 0.0}), 11))); }
    }, "1 a 0/3@110, 2 own 2/0@117, holds 1, 2 a 110>117 own 2=14"},

    {"two of one group", fifo, paths, [](Host& h, int bar) {
        if (bar != 0) return;
        h.enter("a", 3);
        h.send("take", h.after("a", Host::in_group(Host::reduce(3, Limit{121}), 1)));
        h.send("stop", h.after("a", Host::in_group(Host::reduce(3, Stop{100}), 2)));
    }, "1 a 0/3@110, 2 take 3/0@121, stop out of its group, holds 0, 3 a 110>121 take 2=33"},
    {"two of one group that are reached", fifo, paths, [](Host& h, int bar) {
        if (bar != 0) return;
        h.enter("a", 3);
        h.send("take", h.after("a", Host::in_group(Host::reduce(1, Limit{105}), 1)));
        h.send("stop", h.after("a", Host::in_group(Host::reduce(1, Stop{115}), 2)));
    }, "1 a 0/3@110, 1 take 1/0@110, stop out of its group, holds 2, 1 a 110>110 take 1=0"},

    // It ends with the order it waits for. Each call of the script is an order of its own.
    {"the script cancels the entry", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 90); h.send("own", h.after("a", Host::reduce(2))); h.list(); }
        if (bar == 1) { h.strategy_cancel("a"); h.list(); }
    }, "lists a own, lists nothing, own gone, holds 0"},
    {"the script cancels all", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, 90); h.send("own", h.after("a", Host::reduce(2))); }
        if (bar == 1) { h.strategy_cancel_all(); h.list(); }
    }, "lists nothing, own gone, holds 0"},
    {"the script calls the entry again at another price", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, none, 125); h.send("own", h.after("a", Host::reduce(2, Limit{131}))); }
        if (bar == 1) { h.enter("a", 3, none, 126); h.list(); }
    }, "lists a, 3 a 0/3@130, own gone, holds 3"},
    {"the script calls the entry again at its price", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3, none, 125); h.send("own", h.after("a", Host::reduce(2, Limit{131}))); }
        if (bar == 1) { h.enter("a", 3, none, 125); h.list(); }
    }, "lists a, 3 a 0/3@130, own gone, holds 3"},
    {"the group takes the entry out", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) {
            h.enter("a", 3, 90, none, "g");
            h.send("own", h.after("a", Host::reduce(2)));
            h.enter("b", 1, none, 110, "g"); // a stop: at market a script's order is in no group
        }
        if (bar == 1) h.list();
    }, "1 b 0/1@110, lists nothing, own gone, holds 1"},
    {"the host cancels the entry", fifo, paths, [](Host& h, int bar) {
        if (bar != 0) return;
        h.enter("a", 3);
        h.send("own", h.after("a", Host::reduce(2)));
        h.cancel(h.native_working_requests().front().definition->handle);
        h.list();
    }, "lists nothing, own gone, holds 0"},
    {"the host cancels the entry by its label", fifo, paths, [](Host& h, int bar) {
        if (bar != 0) return;
        h.enter("a", 3);
        h.send("own", h.after("a", Host::reduce(2)));
        h.note("cancels ", h.cancel_where("a", NativeRequestField::Label));
        h.list();
    }, "cancels 1, lists nothing, own gone, holds 0"},
    {"the host cancels all", fifo, paths, [](Host& h, int bar) {
        if (bar != 0) return;
        h.enter("a", 3);
        h.send("own", h.after("a", Host::reduce(2)));
        h.list();
        h.note("cancels ", h.cancel_all());
        h.list();
    }, "lists a own, cancels 2, lists nothing, own gone, holds 0"},
    {"the host cancels it", fifo, paths, [](Host& h, int bar) {
        if (bar != 0) return;
        h.enter("a", 3);
        h.send("own", h.after("a", Host::reduce(2)));
        h.cancel(h.sent["own"]);
        h.list();
    }, "lists a, 1 a 0/3@110, own cancelled, holds 3"},
    {"the host replaces it", fifo, paths, [](Host& h, int bar) {
        if (bar != 0) return;
        h.enter("a", 3);
        h.send("own", h.after("a", Host::reduce(2, Limit{131})));
        h.resend("own", h.after("a", Host::reduce(1, Limit{121})));
        h.list();
    }, "lists a own, 1 a 0/3@110, 2 own 1/0@121, holds 2, 1 a 110>121 own 2=11"},
    {"it is listed only once it can trade", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) {
            h.enter("a", 3);
            auto own = h.after("a", Host::reduce(2, Limit{121}));
            std::get<no::WaitForApplied>(own.owner).visibility = no::NativeArmVisibility::PendingUntilArmed;
            h.send("own", own);
        }
        if (bar < 2) h.list();
    }, "lists a, 1 a 0/3@110, lists own, 2 own 2/0@121, holds 1, 2 a 110>121 own 2=22"},
    {"its entry is closed before", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::reduce(2, Limit{131}))); }
        if (bar == 1) h.strategy_close("a");
    }, "1 a 0/3@110, 2 close 3/0@120, own gone, holds 0, 3 a 110>120 close 2=30"},
    {"its entry is closed in part before", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::reduce(2, Limit{131}))); }
        if (bar == 1) h.strategy_close("a", "", 2);
    }, "1 a 0/3@110, 2 close 2/0@120, 3 own 1/0@131, holds 0, 2 a 110>120 close 2=20, 1 a 110>131 own 3=21"},

    // An order that opens no lot has nothing for it.
    {"behind a close of the script", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar != 1) return;
        h.strategy_close("a", "", 2);
        auto own = Host::reduce(1);
        own.owner = no::WaitForApplied{h.native_working_requests().back().definition->handle};
        h.send("own", own);
    }, "1 a 0/3@110, 2 close 2/0@120, own cancelled, holds 1, 2 a 110>120 close 2=20"},
    {"behind a close of the host", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("one", Host::reduce(1, Limit{121})); h.send("two", h.after("one", Host::reduce(1))); }
    }, "1 a 0/3@110, 2 one 1/0@121, two cancelled, holds 2, 1 a 110>121 one 2=11"},
    {"behind a close that is replaced", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar != 1) return;
        h.send("one", Host::reduce(1, Limit{131}));
        h.send("two", h.after("one", Host::reduce(1)));
        h.resend("one", Host::reduce(1, Limit{121}));
        h.list();
    }, "1 a 0/3@110, lists one, 2 one 1/0@121, two gone, holds 2, 1 a 110>121 one 2=11"},
    {"behind one that is replaced under its handle", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar != 1) return;
        h.send("one", Host::reduce(1, Limit{131}));
        h.send("two", h.after("one", Host::reduce(1)));
        h.resend("one", Host::reduce(1, Limit{121}), {false, true});
        h.list();
    }, "1 a 0/3@110, lists two one, 2 one 1/0@121, two cancelled, holds 2, 1 a 110>121 one 2=11"},
    {"behind one that waits itself", fifo, paths, [](Host& h, int bar) {
        if (bar != 0) return;
        h.enter("a", 3);
        h.send("one", h.after("a", Host::reduce(1)));
        h.send("two", h.after("one", Host::reduce(1)));
    }, "1 a 0/3@110, 1 one 1/0@110, two cancelled, holds 2, 1 a 110>110 one 1=0"},
};
} // namespace

int main() { return play(scenes); }
