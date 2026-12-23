// SPDX-License-Identifier: Apache-2.0
// Native orders that wait for an order of the script, and those that a host sends when it hears of
// a fill. When do they have their first turn, at which price, and when do they end without one?
// The test uses only calls that version 1.16.0 already had, and each expected line is what that
// version answers.
#include "host_order_scenes.hpp"

namespace {
using namespace host_order_scenes;
using no::Limit;
using no::Stop;
using no::StopLimit;
using no::Trail;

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
    {"sent between two entries", fifo, paths, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::reduce(1))); h.enter("b", 2); }
    }, "1 a 0/3@110, 1 own 1/0@110, 1 b 0/2@110, holds 4, 1 a 110>110 own 1=0"},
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
