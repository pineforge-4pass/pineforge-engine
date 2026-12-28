// SPDX-License-Identifier: Apache-2.0
// A C++ host on the script interface sends native orders beside its script's calls. They trade
// one position together, in the order in which they were sent. The test uses only calls that
// version 1.16.0 already had, and each expected line is what that version answers. A host's
// openings aren't here, because that version refused them.
#include "host_order_scenes.hpp"

namespace {
using namespace host_order_scenes;

const std::vector<Scene> scenes{
    {"closes alone", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 5);
        if (bar == 1) h.send("reduce", Host::reduce(1));
        if (bar == 2) h.send("transact", Host::order(no::Transact{-1}));
        if (bar == 3) h.send("flatten", Host::flatten());
    }, "1 a 0/5@110, 2 reduce 1/0@120, 3 transact 1/0@130, 4 flatten 3/0@140, holds 0, "
       "1 a 110>120 reduce 2=10, 1 a 110>130 transact 3=20, 3 a 110>140 flatten 4=90"},

    // At one open the order of sending decides, whoever has sent an order and whatever its side.
    {"the host sells, then the script buys", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1)); h.enter("b", 2); }
    }, "1 a 0/3@110, 2 own 1/0@120, 2 b 0/2@120, holds 4, 1 a 110>120 own 2=10"},
    {"the script buys, then the host sells", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("b", 2); h.send("own", Host::reduce(1)); }
    }, "1 a 0/3@110, 2 b 0/2@120, 2 own 1/0@120, holds 4, 1 a 110>120 own 2=10"},
    {"the script sells, then the host buys", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar == 1) { h.enter("b", -2); h.send("own", Host::reduce(1)); }
    }, "1 a 0/-3@110, 2 b 0/-2@120, 2 own 1/0@120, holds -4, -1 a 110>120 own 2=-10"},
    // The second call of `b` changes nothing, so it keeps the turn of the first. The host's child has no place in
    // the queue yet. With a new turn `b` would be in one batch with the purchase, and there that trades first.
    {"the script sells and calls that once more, then the host buys", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar != 1) return;
        h.enter("b", -2);
        h.enter("far", 1, 50);
        h.send("child", h.after("far", Host::reduce(1)));
        h.enter("b", -2);
        h.send("own", Host::order(no::Transact{1}));
    }, "1 a 0/-3@110, 2 b 0/-2@120, 2 own 1/0@120, holds -4, -1 a 110>120 own 2=-10"},

    // A turn takes what the host has left. Behind it a close belongs to the new position.
    {"a close, then a turn of the script", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1)); h.enter("t", -2); }
    }, "1 a 0/3@110, 2 own 1/0@120, 2 t 2/-2@120, holds -2, 1 a 110>120 own 2=10, 2 a 110>120 t 2=20"},
    {"a turn of the script, then a close", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("t", -2); h.send("own", Host::reduce(1)); }
    }, "1 a 0/3@110, 2 t 3/-2@120, 2 own 1/0@120, holds -1, 3 a 110>120 t 2=30, -1 t 120>120 own 2=0"},
    {"a close of a short, then a turn of the script", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar == 1) { h.send("own", Host::reduce(1)); h.enter("t", 2); }
    }, "1 a 0/-3@110, 2 own 1/0@120, 2 t 2/2@120, holds 2, -1 a 110>120 own 2=-10, -2 a 110>120 t 2=-20"},
    {"a flatten, then a turn of the script", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -3);
        if (bar == 1) { h.send("own", Host::flatten()); h.enter("t", 2); }
    }, "1 a 0/-3@110, 2 own 3/0@120, 2 t 0/2@120, holds 2, -3 a 110>120 own 2=-30"},
    {"a flatten at a stop behind a turn", {}, waves, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("t", -2); h.send("own", Host::flatten(no::Stop{133})); }
    }, "1 a 0/3@110, 2 t 3/-2@120, 3 own 2/0@133, holds 0, 3 a 110>120 t 2=30, -2 t 120>133 own 3=-26"},
    {"a flatten at a stop before a turn", {}, waves, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::flatten(no::Stop{100})); h.enter("t", -2); }
    }, "1 a 0/3@110, 2 t 3/-2@120, own gone, holds -2, 3 a 110>120 t 2=30"},

    // The closes of both take from one position.
    {"a flatten, then a close of the script", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::flatten()); h.strategy_close("a"); }
    }, "1 a 0/3@110, 2 own 3/0@120, holds 0, 3 a 110>120 own 2=30"},
    {"a close of the script, then a flatten", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.strategy_close("a"); h.send("own", Host::flatten()); }
    }, "1 a 0/3@110, 2 close 3/0@120, own nothing, holds 0, 3 a 110>120 close 2=30"},
    {"a part, then a close of the script", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1)); h.strategy_close("a"); }
    }, "1 a 0/3@110, 2 own 1/0@120, 2 close 2/0@120, holds 0, 1 a 110>120 own 2=10, 2 a 110>120 close 2=20"},
    // Half of the 3 that the host's order leaves, in whole units: behind that order the call is made again.
    {"a part, then the script closes half", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 4);
        if (bar == 1) { h.send("own", Host::reduce(1)); h.strategy_close("a", "", none, 50); }
    }, "1 a 0/4@110, 2 own 1/0@120, 2 close 1/0@120, holds 2, 1 a 110>120 own 2=10, 1 a 110>120 close 2=10"},
    {"a part, then the script closes all", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1)); h.strategy_close_all(); }
    }, "1 a 0/3@110, 2 own 1/0@120, 2 close 2/0@120, holds 0, 1 a 110>120 own 2=10, 2 a 110>120 close 2=20"},
    {"more than is held", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) for (const char* label : {"one", "two", "three"}) h.send(label, Host::reduce(2));
    }, "1 a 0/3@110, 2 one 2/0@120, 2 two 1/0@120, three nothing, holds 0, "
       "2 a 110>120 one 2=20, 1 a 110>120 two 2=10"},
    // The second half is one of the 2 units that are left.
    {"half of the position", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 4);
        if (bar == 1) h.send("own", Host::part(0.5));
        if (bar == 2) { h.send("half", Host::part(0.5)); h.strategy_close("a", "", 1); }
    }, "1 a 0/4@110, 2 own 2/0@120, 3 half 1/0@130, 3 close 1/0@130, holds 0, "
       "2 a 110>120 own 2=20, 1 a 110>130 half 3=20, 1 a 110>130 close 3=20"},

    // A close for one lot takes that lot in the list of trades. The script's own closes go on
    // counting by its rule: the oldest units first, or those of the entry it names.
    {"a close for the second lot", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 2);
        if (bar == 1) h.enter("b", 3);
        if (bar == 2) h.send("own", h.of_lot("b", Host::reduce(3)));
        if (bar == 3) h.strategy_close("b");
    }, "1 a 0/2@110, 2 b 0/3@120, 3 own 3/0@130, 4 close 2/0@140, holds 0, "
       "3 b 120>130 own 3=30, 2 a 110>140 close 4=60"},
    {"a close for the second lot, any", {true}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 2);
        if (bar == 1) h.enter("b", 3);
        if (bar == 2) h.send("own", h.of_lot("b", Host::reduce(3)));
        if (bar == 3) h.strategy_close("b");
    }, "1 a 0/2@110, 2 b 0/3@120, 3 own 3/0@130, holds 2, 3 b 120>130 own 3=30"},
    {"a close for the second lot at once", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 2);
        if (bar == 1) h.enter("b", 3);
        if (bar == 2) { h.send("own", h.of_lot("b", Host::reduce(3))); h.at_once("own"); }
        if (bar == 3) h.strategy_close("a");
    }, "1 a 0/2@110, 2 b 0/3@120, 2 own 3/0@120, holds 2, 3 b 120>120 own 2=0"},
    {"a close for the second lot at once, any", {true}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 2);
        if (bar == 1) h.enter("b", 3);
        if (bar == 2) { h.send("own", h.of_lot("b", Host::reduce(3))); h.at_once("own"); }
        if (bar == 3) h.strategy_close("a");
    }, "1 a 0/2@110, 2 b 0/3@120, 2 own 3/0@120, 4 close 2/0@140, holds 0, "
       "3 b 120>120 own 2=0, 2 a 110>140 close 4=60"},
    {"a part of the second lot", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 2);
        if (bar == 1) h.enter("b", 3);
        if (bar == 2) { h.send("own", h.of_lot("b", Host::reduce(1))); h.strategy_close("b"); }
    }, "1 a 0/2@110, 2 b 0/3@120, 3 own 1/0@130, 3 close 3/0@130, holds 1, "
       "1 b 120>130 own 3=10, 2 a 110>130 close 3=40, 1 b 120>130 close 3=10"},
    {"a part of the second lot, any", {true}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 2);
        if (bar == 1) h.enter("b", 3);
        if (bar == 2) { h.send("own", h.of_lot("b", Host::reduce(1))); h.strategy_close("b"); }
    }, "1 a 0/2@110, 2 b 0/3@120, 3 own 1/0@130, 3 close 2/0@130, holds 2, "
       "1 b 120>130 own 3=10, 2 b 120>130 close 3=20"},
    {"a part of two lots", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 2);
        if (bar == 1) h.enter("b", 3);
        if (bar == 2) h.send("own", Host::reduce(3));
    }, "1 a 0/2@110, 2 b 0/3@120, 3 own 3/0@130, holds 2, 2 a 110>130 own 3=40, 1 b 120>130 own 3=10"},
    {"a part of two lots, any", {true}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 2);
        if (bar == 1) h.enter("b", 3);
        if (bar == 2) h.send("own", Host::reduce(3));
    }, "1 a 0/2@110, 2 b 0/3@120, 3 own 3/0@130, holds 2, 2 a 110>130 own 3=40, 1 b 120>130 own 3=10"},

    // Prices.
    {"an exit of the script behind a part", {}, waves, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.leave("x", "a", 143, 90); }
        if (bar == 1) h.send("own", Host::reduce(1));
    }, "1 a 0/3@110, 2 own 1/0@120, 4 x 2/0@143, holds 0, 1 a 110>120 own 2=10, 2 a 110>143 x 4=66"},
    {"a flatten behind an exit of the script", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.leave("x", "a", 115, none); h.send("own", Host::flatten()); }
    }, "1 a 0/3@110, 2 x 3/0@120, own nothing, holds 0, 3 a 110>120 x 2=30"},
    {"a flatten between two calls of the same exit", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.leave("x", "a", 115, none); h.send("own", Host::flatten()); h.leave("x", "a", 115, none); }
    }, "1 a 0/3@110, 2 x 3/0@120, own nothing, holds 0, 3 a 110>120 x 2=30"},

    // The script has called for the next open. Before that the host closes at once. An exit and a
    // close take what is left then, and a turn opens its own units all the same.
    {"an exit of the script, then a part at once", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.leave("x", "a", 105, none); h.send("own", Host::reduce(1)); h.at_once("own"); }
    }, "1 a 0/3@110, 1 own 1/0@110, 2 x 2/0@120, holds 0, 1 a 110>110 own 1=0, 2 a 110>120 x 2=20"},
    {"an exit of the script, then all at once", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.leave("x", "a", 105, none); h.send("own", Host::flatten()); h.at_once("own"); }
    }, "1 a 0/3@110, 1 own 3/0@110, holds 0, 3 a 110>110 own 1=0"},
    {"a close of the script, then a part at once", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.strategy_close("a"); h.send("own", Host::reduce(1)); h.at_once("own"); }
    }, "1 a 0/3@110, 1 own 1/0@110, 2 close 2/0@120, holds 0, 1 a 110>110 own 1=0, 2 a 110>120 close 2=20"},
    {"the script closes two of four, then three at once", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 4);
        if (bar == 1) { h.strategy_close("a", "", 2); h.send("own", Host::reduce(3)); h.at_once("own"); }
    }, "1 a 0/4@110, 1 own 3/0@110, 2 close 1/0@120, holds 0, 3 a 110>110 own 1=0, 1 a 110>120 close 2=10"},
    // Two of `a` are left behind the host's order, so the close has two units, and `b` stays whole.
    {"the script closes one of two entries, then a part at once", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.enter("b", 2);
        if (bar == 2) { h.strategy_close("a"); h.send("own", Host::reduce(1)); h.at_once("own"); }
    }, "1 a 0/3@110, 2 b 0/2@120, 2 own 1/0@120, 3 close 2/0@130, holds 2, 1 a 110>120 own 2=10, "
       "2 a 110>130 close 3=40"},
    {"a close and an entry of the script, then all at once, any", {true}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.strategy_close("a"); h.enter("t", -2); h.send("own", Host::flatten()); h.at_once("own"); }
    }, "1 a 0/3@110, 1 own 3/0@110, 2 t 0/-2@120, holds -2, 3 a 110>110 own 1=0"},
    {"a turn of the script, then a part at once", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("t", -2); h.send("own", Host::reduce(1)); h.at_once("own"); }
    }, "1 a 0/3@110, 1 own 1/0@110, 2 t 2/-2@120, holds -2, 1 a 110>110 own 1=0, 2 a 110>120 t 2=20"},
    {"a turn of the script, then all at once", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("t", -2); h.send("own", Host::flatten()); h.at_once("own"); }
    }, "1 a 0/3@110, 1 own 3/0@110, 2 t 0/-2@120, holds -2, 3 a 110>110 own 1=0"},
    {"a turn of the script, then all at once in the notice before it", {}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("part", Host::reduce(1)); h.enter("t", -2); }
    }, "1 a 0/3@110, 2 part 1/0@120, 2 own 2/0@120, 2 t 0/-2@120, holds -2, 1 a 110>120 part 2=10, "
       "2 a 110>120 own 2=20", [](Host& h, const std::string& filled) {
        if (filled != "part") return;
        h.send("own", Host::flatten());
        h.at_once("own");
    }},

    {"a trail", {}, falls, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(2, no::Trail{5, 118.0}));
    }, "1 a 0/3@110, 3 own 2/0@115, holds 1, 2 a 110>115 own 3=10"},
    {"two closes of one cohort", {}, waves, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar != 1) return;
        auto take = Host::reduce(1, no::Limit{133}), stop = Host::flatten(no::Stop{100});
        take.group = stop.group = no::Member{7};
        h.send("take", take);
        h.send("stop", stop);
    }, "1 a 0/3@110, 3 take 1/0@133, holds 2, 1 a 110>133 take 3=23"},

    // A close that waits for an order of the script.
    {"a child", {}, waves, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 3); h.send("own", h.after("a", Host::reduce(2, no::Limit{123}))); }
    }, "1 a 0/3@110, 2 own 2/0@123, holds 1, 2 a 110>123 own 2=26"},
    {"a child for all that its parent opens", {}, waves, [](Host& h, int bar) {
        if (bar == 0) {
            h.enter("a", 3);
            h.send("own", h.after("a", Host::order(no::Reduce{no::OwnerOpenedUnits{}}, no::Limit{123})));
        }
    }, "1 a 0/3@110, 2 own 3/0@123, holds 0, 3 a 110>123 own 2=39"},

    // The script withdraws its own orders. The host withdraws all of them.
    {"the script cancels all", {}, waves, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) {
            h.send("own", Host::reduce(1, no::Limit{133}));
            h.strategy_cancel_all();
            h.strategy_cancel("own");
            h.list();
        }
    }, "1 a 0/3@110, lists own, 3 own 1/0@133, holds 2, 1 a 110>133 own 3=23"},
    // The number of a request is a name like any other for the script.
    {"an entry with the number of a request", {}, waves, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1, no::Limit{143}));
        const auto number = std::to_string(h.sent["own"].incarnation);
        if (bar == 2) h.enter(number.c_str(), 1, 90);
        if (bar == 3) { h.strategy_close(number); h.strategy_cancel(number); }
    }, "1 a 0/3@110, 4 own 1/0@143, holds 2, 1 a 110>143 own 4=33"},
    {"the host cancels all", {}, waves, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) {
            h.enter("b", 1, 90);
            h.leave("x", "a", 143, 80);
            h.send("own", Host::reduce(1, no::Limit{133}));
            h.list();
            h.note("cancels ", h.cancel_all());
            h.list();
        }
    }, "1 a 0/3@110, lists b x x own, cancels 4, lists nothing, own cancelled, holds 3"},

    // The host hears of a fill before the next order trades. What it sends then waits for the
    // next price, unless it asks for the execution itself.
    {"sent at a fill", {}, waves, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
    }, "1 a 0/3@110, 2 own 1/0@120, holds 2, 1 a 110>120 own 2=10",
     [](Host& h, const std::string& filled) { if (filled == "a") h.send("own", Host::reduce(1)); }},
    {"executed at a fill", {}, waves, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
    }, "1 a 0/3@110, 1 own 1/0@110, holds 2, 1 a 110>110 own 1=0",
     [](Host& h, const std::string& filled) {
        if (filled != "a") return;
        h.send("own", Host::reduce(1));
        h.at_once("own");
    }},
    {"executed ahead of the script's next order", {}, waves, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("part", Host::reduce(1));
        if (bar == 2) { h.enter("b", 2); h.enter("c", 4); }
    }, "1 a 0/3@110, 2 part 1/0@120, 3 b 0/2@130, 3 own 4/0@130, 3 c 0/4@130, holds 4, "
       "1 a 110>120 part 2=10, 2 a 110>130 own 3=40, 2 b 130>130 own 3=0",
     [](Host& h, const std::string& filled) {
        if (filled != "b") return;
        h.send("own", Host::flatten());
        h.at_once("own");
    }},

    // The script counts its own filled orders for its limit. It calculates after the host's, too.
    {"three filled orders a day", {}, steps, [](Host& h, int bar) {
        h.set_pine_risk_max_intraday_filled_orders(3);
        if (bar == 0) h.enter("a", 5);
        if (bar == 1) h.send("one", Host::reduce(1));
        if (bar == 2) h.send("two", Host::reduce(1));
        if (bar == 3) h.enter("b", 1);
    }, "1 a 0/5@110, 2 one 1/0@120, 3 two 1/0@130, 4 b 0/1@140, holds 4, "
       "1 a 110>120 one 2=10, 1 a 110>130 two 3=20"},
    {"a calculation after each fill", {false, false, true}, waves, [](Host& h, int bar) {
        h.note("calculates ", bar);
        if (bar == 0) h.enter("a", 3);
        if (bar == 1 && !h.sent.count("own")) h.send("own", Host::reduce(1));
    }, "calculates 0, 1 a 0/3@110, calculates 1, calculates 1, 2 own 1/0@120, calculates 2, "
       "calculates 2, calculates 3, calculates 4, calculates 5, holds 2, 1 a 110>120 own 2=10"},
    {"orders at the close they are sent at", {false, true}, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) h.send("own", Host::reduce(1));
        if (bar == 2) { h.send("more", Host::reduce(1)); h.enter("b", 2); }
    }, "0 a 0/3@100, 1 own 1/0@110, 2 more 1/0@120, 2 b 0/2@120, holds 3, "
       "1 a 100>110 own 1=10, 1 a 100>120 more 2=20"},
    // Bar 1 ends at 108. The way of bar 2 goes from 120 up to 121 first.
    {"a close at market and a limit from one close", {false, true}, paths, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.send("own", Host::reduce(1)); h.send("limit", Host::reduce(1, no::Limit{121})); }
    }, "0 a 0/3@100, 1 own 1/0@108, 2 limit 1/0@121, holds 1, "
       "1 a 100>108 own 1=8, 1 a 100>121 limit 2=21"},
};
} // namespace

int main() { return play(scenes); }
