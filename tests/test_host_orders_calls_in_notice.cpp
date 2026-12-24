// SPDX-License-Identifier: Apache-2.0
// The script has several orders due at one price. The first of them fills, and in the notice of that fill the program
// calls the script's functions, while the others still have their turns there. The call trades behind all of them, and
// its size is right for what they leave: a close never sells more than is held then, and an entry closes what stands
// against it and opens its own units. One id has one order: a new entry or plain order takes the older one away, a call
// that is refused doesn't, and closes stand beside each other. The calls of one notice count on each other as those of
// one calculation do.
//
// Whoever puts an exit to sleep there, or takes away what had put it to sleep, has to bring the look that wakes it.
// Else it sleeps for good, and the position has lost its stop without a word.
//
// Each row has beside it what 1.16.0 prints, up to the position at the end. That version trades what a notice calls at
// market only at the next opening, so it says bar 3 and 130 there. What is held at the end is the same.
#include "host_order_scenes.hpp"

namespace {
using namespace host_order_scenes;

using Reply = std::function<void(Host&, const std::string&)>;
Reply when_s_fills(std::function<void(Host&)> call) {
    return [call = std::move(call)](Host& h, const std::string& filled) {
        if (filled == "s") call(h);
    };
}

void plain(Host& h, const char* id, double units, double limit = none) {
    h.names.insert(id);
    h.strategy_order(id, units > 0, units > 0 ? units : -units, limit);
}
// Two purchases at one opening. The second one has its turn behind the notice of the first.
void two_entries(Host& h, int bar) {
    if (bar == 1) { h.enter("s", 2); h.enter("t", 1); h.sent["t"]; } // so the log says how `t` has ended
    if (bar == 2) h.list();
}
void two_lots(Host& h, int bar) {
    if (bar == 1) { h.enter("s", 2); h.enter("t", 4); }
}
// A purchase, and behind it the sale of the three units that are held.
void entry_and_close(Host& h, int bar) {
    if (bar == 0) h.enter("a", 3);
    if (bar == 1) { h.enter("s", 2); h.strategy_close("a"); }
}
// The same with one unit held, and the sale of one.
void entry_and_sale(Host& h, int bar) {
    if (bar == 0) h.enter("a", 1);
    if (bar == 1) { h.enter("s", 1); plain(h, "u", -1); }
}
// The same close two times, beside a purchase at a stop. The second one finds nothing left to close.
void close_twice(Host& h, int bar) {
    if (bar == 0) h.enter("a", 3);
    if (bar == 1) { h.enter("s", 2, none, 115); h.strategy_close("a"); h.strategy_close("a"); }
}
// The price has passed the exit's stop as its entry fills.
void entry_and_stop(Host& h, int bar) {
    if (bar == 1) { h.enter("s", 2); h.leave("x", "s", none, 130); }
    if (bar == 2) h.list();
}

const std::vector<Scene> scenes{
    // "2 s 0/2@120, lists t, 3 t 0/3@130, holds 5"
    {"an entry that still waits, called again with other units", fifo, steps, two_entries,
     "2 s 0/2@120, 2 t 0/3@120, lists nothing, t cancelled, holds 5",
     when_s_fills([](Host& h) { h.enter("t", 3); })},
    // "2 s 0/2@120, lists t, holds 2"
    {"the same, with a price that is not reached here", fifo, steps, two_entries,
     "2 s 0/2@120, lists t, t cancelled, holds 2", when_s_fills([](Host& h) { h.enter("t", 1, 90); })},
    // The same print as here.
    {"the same, with more units than the account can pay", fifo, steps, two_entries,
     "2 s 0/2@120, 2 t 0/1@120, lists nothing, holds 3", when_s_fills([](Host& h) { h.enter("t", 20000); })},
    // "2 s 0/2@120, lists t, 3 t 0/3@130, holds 5"
    {"the same, as a plain order", fifo, steps, two_entries,
     "2 s 0/2@120, 2 t 0/3@120, lists nothing, t cancelled, holds 5",
     when_s_fills([](Host& h) { plain(h, "t", 3); })},

    // "1 a 0/3@110, 2 s 0/2@120, 2 close 3/0@120, 3 close 2/0@130, holds 0"
    {"a close of everything while a close by name still waits", fifo, steps, entry_and_close,
     "1 a 0/3@110, 2 s 0/2@120, 2 close 3/0@120, 2 close 2/0@120, holds 0, 3 a 110>120 close 2=30, "
     "2 s 120>120 close 2=0", when_s_fills([](Host& h) { h.strategy_close_all(); })},
    // "1 a 0/3@110, 2 s 0/2@120, 2 close 3/0@120, 3 close 2/0@130, holds 0"
    {"the same close by name once more", fifo, steps, entry_and_close,
     "1 a 0/3@110, 2 s 0/2@120, 2 close 3/0@120, 2 close 2/0@120, holds 0, 3 a 110>120 close 2=30, "
     "2 s 120>120 close 2=0", when_s_fills([](Host& h) { h.strategy_close("a"); })},
    // "1 a 0/3@110, 2 s 0/2@120, 2 close 3/0@120, 3 close 1/0@130, holds 1"
    {"the same for one unit", fifo, steps, entry_and_close,
     "1 a 0/3@110, 2 s 0/2@120, 2 close 3/0@120, 2 close 1/0@120, holds 1, 3 a 110>120 close 2=30, "
     "1 s 120>120 close 2=0", when_s_fills([](Host& h) { h.strategy_close("a", "", 1); })},
    // The sale has closed all when the program calls, so there is nothing for its close. The same print as here.
    {"a close of everything while nothing is held, and an entry that still waits", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { plain(h, "s", -3); h.enter("t", -2); }
    }, "1 a 0/3@110, 2 s 3/0@120, 2 t 0/-2@120, holds -2, 3 a 110>120 s 2=30",
     when_s_fills([](Host& h) { h.strategy_close_all(); })},
    // A limit trades behind the orders at market, one at a time, and it is not known at the call that it will.
    // "1 a 0/4@110, 2 s 0/3@120, 2 close 1/0@120, 2 u 2/0@120, 3 close 4/0@130, holds 0"
    {"a close of everything while a close and a limit still wait", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 4);
        if (bar == 1) { h.enter("s", 3); h.strategy_close("a", "", 1); plain(h, "u", -2, 100); }
    }, "1 a 0/4@110, 2 s 0/3@120, 2 close 1/0@120, 2 u 2/0@120, 2 close 4/0@120, holds 0, 1 a 110>120 close 2=10, "
       "2 a 110>120 u 2=20, 1 a 110>120 close 2=10, 3 s 120>120 close 2=0",
     when_s_fills([](Host& h) { h.strategy_close_all(); })},
    // The notice of `s` executes an order of the program at once, and the call comes in the notice of that fill. There
    // such an order opens nothing: "2 s 0/2@120, 2 t 0/4@120, own refused, holds 6"
    {"a close of everything in a notice within the notice, while an entry still waits", fifo, steps, two_lots,
     "2 s 0/2@120, 2 own 0/1@120, 2 t 0/4@120, 2 close 7/0@120, holds 0, 2 s 120>120 close 2=0, "
     "1 own 120>120 close 2=0, 4 t 120>120 close 2=0", [](Host& h, const std::string& filled) {
         if (filled == "own") h.strategy_close_all();
         if (filled != "s") return;
         h.send("own", Host::order(no::Transact{1}));
         h.replying = false; // so the scene hears of the next fill, too
         h.at_once("own");
     }},
    // There, too, the entry that waits is found by its id. "2 s 0/2@120, 2 t 0/1@120, own refused, holds 3"
    {"an entry that still waits, called again in such a notice", fifo, steps, two_entries,
     "2 s 0/2@120, 2 own 0/1@120, 2 t 0/3@120, lists nothing, t cancelled, holds 6",
     [](Host& h, const std::string& filled) {
         if (filled == "own") h.enter("t", 3);
         if (filled != "s") return;
         h.send("own", Host::order(no::Transact{1}));
         h.replying = false;
         h.at_once("own");
     }},
    // Where a close belongs to the lots of its entry, a sale that still waits cuts the lot under it.
    // "2 s 0/4@120, 2 u 2/0@120, 3 close 2/0@130, holds 0"
    {"the same, any, while a sale still waits", any, steps, [](Host& h, int bar) {
        if (bar == 1) { h.enter("s", 4); plain(h, "u", -2); }
    }, "2 s 0/4@120, 2 u 2/0@120, 2 close 2/0@120, holds 0, 2 s 120>120 u 2=0, 2 s 120>120 close 2=0",
     when_s_fills([](Host& h) { h.strategy_close_all(); })},
    // There each lot has a close of its own. The second call changes them all.
    // "1 a 0/2@110, 2 s 0/2@120, 2 t 0/3@120, 3 close 7/0@130, holds 0"
    {"a close of everything called twice, any, while an entry still waits", any, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 2);
        if (bar == 1) { h.enter("s", 2); h.enter("t", 3); }
    }, "1 a 0/2@110, 2 s 0/2@120, 2 t 0/3@120, 2 close 2/0@120, 2 close 2/0@120, 2 close 3/0@120, holds 0, "
       "2 a 110>120 close 2=20, 2 s 120>120 close 2=0, 3 t 120>120 close 2=0",
     when_s_fills([](Host& h) { h.strategy_close_all(); h.strategy_close_all(); })},
    // "1 a 0/-4@110, 2 s 0/-1@120, 3 u 3/0@130, 3 close 2/0@130, holds 0"
    {"a plain order and a close of everything behind it, any", any, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -4);
        if (bar == 1) h.enter("s", -1);
    }, "1 a 0/-4@110, 2 s 0/-1@120, 2 u 3/0@120, 2 close 2/0@120, holds 0, -3 a 110>120 u 2=-30, "
       "-1 a 110>120 close 2=-10, -1 s 120>120 close 2=0",
     when_s_fills([](Host& h) { plain(h, "u", 3); h.strategy_close_all(); })},
    // The entry closes all that is held, also what opens behind the calls. So nothing is left for the close.
    // "2 s 0/2@120, 2 t 0/4@120, 3 close 6/0@130, 3 n 0/-1@130, holds -1"
    {"an entry on the other side and a close of everything behind it, any", any, steps, two_lots,
     "2 s 0/2@120, 2 t 0/4@120, 2 n 6/-1@120, holds -1, 2 s 120>120 n 2=0, 4 t 120>120 n 2=0",
     when_s_fills([](Host& h) { h.enter("n", -1); h.strategy_close_all(); })},
    // The other way round the entry has its turn behind the close of the later lot, too. The same print as above.
    {"the same two, the close first", any, steps, two_lots,
     "2 s 0/2@120, 2 t 0/4@120, 2 close 2/0@120, 2 close 4/0@120, 2 n 0/-1@120, holds -1, 2 s 120>120 close 2=0, "
     "4 t 120>120 close 2=0", when_s_fills([](Host& h) { h.strategy_close_all(); h.enter("n", -1); })},
    // The close was called first, so the exit gets nothing of the lot that opens behind both calls.
    // "2 s 0/1@120, 2 t 0/4@120, 3 close 5/0@130, holds 0"
    {"a close of everything, any, and an exit for the entry that still waits", any, steps, [](Host& h, int bar) {
        if (bar == 1) { h.enter("s", 1); h.enter("t", 4); }
    }, "2 s 0/1@120, 2 t 0/4@120, 2 close 1/0@120, 2 close 4/0@120, holds 0, 1 s 120>120 close 2=0, "
       "4 t 120>120 close 2=0",
     when_s_fills([](Host& h) { h.strategy_close_all(); h.leave("x", "t", none, 90); })},
    // At its call the script's sale was to close all that is held. So its close behind that has no units, and this one
    // gives it none. "1 a 0/4@110, 2 s 0/2@120, 2 t 6/-1@120, 3 close 1/0@130, holds 0"
    {"a close of everything, any, while a close without units still waits", any, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 4);
        if (bar == 1) { h.enter("s", 2); h.enter("t", -1); h.strategy_close("a"); }
    }, "1 a 0/4@110, 2 s 0/2@120, 2 t 6/-1@120, 2 close 1/0@120, holds 0, 4 a 110>120 t 2=40, 2 s 120>120 t 2=0, "
       "-1 t 120>120 close 2=0", when_s_fills([](Host& h) { h.strategy_close_all(); })},
    // Where the script calls one close twice, it has no units until the next look at the lot. A cancel brings one,
    // whatever it finds. The same print as here.
    {"a cancel that finds nothing, any, while a close called twice has no units", any, steps, close_twice,
     "1 a 0/3@110, 2 s 0/2@120, 2 close 3/0@120, holds 2, 3 a 110>120 close 2=30",
     when_s_fills([](Host& h) { h.strategy_cancel("s"); })},
    // A close of the program brings one, too. The script's close trades then, ahead of both calls, and nothing is left
    // for the entry to close. "1 a 0/3@110, 2 s 0/2@120, 2 close 3/0@120, 3 close 2/0@130, 3 n 0/-1@130, holds -1"
    {"a close of everything and an entry on the other side, any, while that close has none", any, steps, close_twice,
     "1 a 0/3@110, 2 s 0/2@120, 2 close 3/0@120, 2 close 2/0@120, 2 n 0/-1@120, holds -1, 3 a 110>120 close 2=30, "
     "2 s 120>120 close 2=0", when_s_fills([](Host& h) { h.strategy_close_all(); h.enter("n", -1); })},
    // A close of one unit leaves the rest of that lot its exits.
    // "2 s 0/2@120, 2 t 0/4@120, 3 close 1/0@130, 4 x 1/0@140, holds 4"
    {"a close of one unit, any, and an exit that is not reached here", any, steps, two_lots,
     "2 s 0/2@120, 2 t 0/4@120, 2 close 1/0@120, 4 x 1/0@140, holds 4, 1 s 120>120 close 2=0, 1 s 120>140 x 4=20",
     when_s_fills([](Host& h) { h.leave("x", "s", 135, none); h.strategy_close("s", "", 1); })},
    // The script's exit has its turn before the close.
    // "1 a 0/4@110, 2 s 0/2@120, 2 x 1/0@120, 3 close 1/0@130, holds 4"
    {"the same while an exit of that lot still waits at a limit", any, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 4);
        if (bar != 1) return;
        h.enter("s", 2);
        h.names.insert("x");
        h.strategy_exit("x", "a", 115, none, none, none, none, 100, "", 1);
    }, "1 a 0/4@110, 2 s 0/2@120, 2 x 1/0@120, 2 close 1/0@120, holds 4, 1 a 110>120 x 2=10, 1 a 110>120 close 2=10",
     when_s_fills([](Host& h) { h.strategy_close("a", "", 1); })},
    // Together the two close what the entry has opened. There the exit gives way to the close:
    // "1 a 0/4@110, 2 s 0/2@120, 3 close 4/0@130, holds 2"
    {"a close by name while an exit of its entry still waits", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 4);
        if (bar != 1) return;
        h.enter("s", 2);
        h.names.insert("x");
        h.strategy_exit("x", "a", none, 130, none, none, none, 100, "", 1);
    }, "1 a 0/4@110, 2 s 0/2@120, 2 x 1/0@120, 2 close 3/0@120, holds 2, 1 a 110>120 x 2=10, 3 a 110>120 close 2=30",
     when_s_fills([](Host& h) { h.strategy_close("a"); })},
    // The one that trades first takes all, and the other has nothing left. There that is the exit:
    // "2 s 0/2@120, 2 t 0/1@120, 2 x 3/0@120, lists nothing, holds 0"
    {"a close of everything, and an exit whose stop the price has passed", fifo, steps, two_entries,
     "2 s 0/2@120, 2 t 0/1@120, 2 close 3/0@120, lists nothing, holds 0, 2 s 120>120 close 2=0, "
     "1 t 120>120 close 2=0", when_s_fills([](Host& h) { h.strategy_close_all(); h.leave("x", "", none, 130); })},
    // The exit buys for each lot, and so also the unit that the plain order has bought. It does the same in a
    // calculation of the script. When the older orders are through, the exit of `s` gets that unit back and stands
    // behind the one of `u`. "2 s 0/-3@120, 2 u 0/-1@120, 2 x 4/0@120, 3 n 0/1@130, holds 1"
    {"a plain purchase, and an exit for all whose stop the price has passed", fifo, steps, [](Host& h, int bar) {
        if (bar == 1) { h.enter("s", -3); plain(h, "u", -1); }
    }, "2 s 0/-3@120, 2 u 0/-1@120, 2 n 1/0@120, 2 x 1/0@120, 2 x 2/1@120, holds 1, -1 s 120>120 n 2=0, "
       "-1 s 120>120 x 2=0, -1 s 120>120 x 2=0, -1 u 120>120 x 2=0",
     when_s_fills([](Host& h) { plain(h, "n", 1); h.leave("x", "", none, 110); })},

    // "2 s 0/3@120, 2 t 0/2@120, 3 n 5/-4@130, holds -4"
    {"an entry on the other side while a purchase still waits", fifo, steps, [](Host& h, int bar) {
        if (bar == 1) { h.enter("s", 3); h.enter("t", 2, none, 115); }
    }, "2 s 0/3@120, 2 t 0/2@120, 2 n 5/-4@120, holds -4, 3 s 120>120 n 2=0, 2 t 120>120 n 2=0",
     when_s_fills([](Host& h) { h.enter("n", -4); })},
    // At the call there is nothing to close behind `n`. The purchase of the close trades ahead of that sale.
    // "2 s 0/1@120, 2 u 1/-4@120, 3 close 4/0@130, 3 n 0/-3@130, holds -3"
    {"an entry on the other side and a close of everything, before a sale", fifo, steps, [](Host& h, int bar) {
        if (bar == 1) { h.enter("s", 1); plain(h, "u", -5); }
    }, "2 s 0/1@120, 2 u 1/-4@120, 2 close 4/0@120, 2 n 0/-3@120, holds -3, 1 s 120>120 u 2=0, "
       "-4 u 120>120 close 2=0", when_s_fills([](Host& h) { h.enter("n", -3); h.strategy_close_all(); })},
    // Five openings are the limit. At the call there are four. The same print as here.
    {"an entry while the last one that is allowed still waits", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 1); h.enter("b", 1); h.enter("c", 1); }
        if (bar == 1) { h.enter("s", 1); h.enter("t", 1); }
    }, "1 a 0/1@110, 1 b 0/1@110, 1 c 0/1@110, 2 s 0/1@120, 2 t 0/1@120, holds 5",
     when_s_fills([](Host& h) { h.enter("n", 1); })},
    // At the call there are five. That the exit makes room for another one comes too late. The same print as here.
    {"an entry above the limit while an exit still waits", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) { h.enter("a", 1); h.enter("b", 1); h.enter("c", 1); h.enter("d", 1); }
        if (bar == 1) { h.enter("s", 1); h.leave("x", "a", 115, none); }
    }, "1 a 0/1@110, 1 b 0/1@110, 1 c 0/1@110, 1 d 0/1@110, 2 s 0/1@120, 2 x 1/0@120, holds 4, 1 a 110>120 x 2=10",
     when_s_fills([](Host& h) { h.enter("n", 2); })},
    // The second call counts on the first one, as in a calculation of the script. That one has turned the position.
    // "2 s 0/-4@120, 3 n 2/0@130, holds -2"
    {"an entry on the other side, called twice in the notice", fifo, steps, [](Host& h, int bar) {
        if (bar == 1) h.enter("s", -4);
    }, "2 s 0/-4@120, 2 n 2/0@120, holds -2, -2 s 120>120 n 2=0",
     when_s_fills([](Host& h) { h.enter("n", 3); h.enter("n", 2); })},
    // So it has its own unit alone, whatever the sale leaves. "2 s 0/4@120, 2 u 3/0@120, 3 n 1/0@130, holds 0"
    {"the same before a sale", fifo, steps, [](Host& h, int bar) {
        if (bar == 1) { h.enter("s", 4); plain(h, "u", -3); }
    }, "2 s 0/4@120, 2 u 3/0@120, 2 n 1/0@120, holds 0, 3 s 120>120 u 2=0, 1 s 120>120 n 2=0",
     when_s_fills([](Host& h) { h.enter("n", -2); h.enter("n", -1); })},
    // "1 a 0/1@110, 2 s 0/1@120, 2 u 1/0@120, 3 n 1/-2@130, holds -2"
    {"a plain order, and an entry in its place, before a sale", fifo, steps, entry_and_sale,
     "1 a 0/1@110, 2 s 0/1@120, 2 u 1/0@120, 2 n 1/-2@120, holds -2, 1 a 110>120 u 2=10, 1 s 120>120 n 2=0",
     when_s_fills([](Host& h) { plain(h, "n", -2); h.enter("n", -3); })},
    // The cancel gives back what both have sold. So the last call has nothing to close.
    // "1 a 0/1@110, 2 s 0/1@120, 2 u 1/0@120, 3 m 0/1@130, holds 2"
    {"the same, then a cancel and another entry", fifo, steps, entry_and_sale,
     "1 a 0/1@110, 2 s 0/1@120, 2 u 1/0@120, 2 m 0/1@120, holds 2, 1 a 110>120 u 2=10",
     when_s_fills([](Host& h) { plain(h, "n", -2); h.enter("n", -3); h.strategy_cancel("n"); h.enter("m", 1); })},
    // The script has called `t` for the six units that `u` would have left, and for its own four. The same print as
    // here.
    {"an order is taken away on which an entry had counted", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.enter("s", 4); plain(h, "u", -1); h.sent["u"]; h.enter("t", -4); }
    }, "1 a 0/3@110, 2 s 0/4@120, 2 t 7/-4@120, u cancelled, holds -4, 3 a 110>120 t 2=30, 4 s 120>120 t 2=0",
     when_s_fills([](Host& h) { h.strategy_cancel("u"); })},
    // The exit sleeps for the sale of the script. When that never comes, it wakes all the same. The same print as here.
    {"an order is taken away that had put an exit to sleep", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 3);
        if (bar == 1) { h.leave("x", "a", 135, none); h.enter("s", 2); plain(h, "u", -1); h.sent["u"]; }
    }, "1 a 0/3@110, 2 s 0/2@120, 4 x 3/0@140, u cancelled, holds 2, 3 a 110>140 x 4=90",
     when_s_fills([](Host& h) { h.strategy_cancel("u"); })},
    // The script has called its close for the lots that it saw, without `s`. There the close trades first:
    // "1 a 0/4@110, 2 close 4/0@120, 2 s 0/2@120, holds 2"
    {"a cancel that finds nothing, while a close of everything still waits", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 4);
        if (bar == 1) { h.enter("s", 2); h.strategy_close_all(); }
    }, "1 a 0/4@110, 2 s 0/2@120, 2 close 4/0@120, holds 2, 4 a 110>120 close 2=40",
     when_s_fills([](Host& h) { h.strategy_cancel("s"); })},
    // The close takes all of `a`. So the exit behind it has no units, and the cancel gives it none of `s`.
    // "1 a 0/4@110, 2 close 4/0@120, 2 s 0/2@120, holds 2"
    {"the same, and an exit of that entry whose stop the price has passed", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 4);
        if (bar == 1) { h.strategy_close_all(); h.leave("x", "a", none, 130); h.enter("s", 2); }
    }, "1 a 0/4@110, 2 s 0/2@120, 2 close 4/0@120, holds 2, 4 a 110>120 close 2=40",
     when_s_fills([](Host& h) { h.strategy_cancel("s"); })},

    // "2 s 0/2@120, lists x, holds 2"
    {"an exit that still waits, called again with a stop that is not reached here", fifo, steps, entry_and_stop,
     "2 s 0/2@120, lists x, holds 2", when_s_fills([](Host& h) { h.leave("x", "s", none, 90); })},
    // The same print as here.
    {"the same, with another stop that the price has passed", fifo, steps, entry_and_stop,
     "2 s 0/2@120, 2 x 2/0@120, lists nothing, holds 0, 2 s 120>120 x 2=0",
     when_s_fills([](Host& h) { h.leave("x", "s", none, 125); })},
    // The same print, but the unit is one of `t` there. The list of the trades books one of the oldest lot here, as it
    // does for the script's own exits.
    {"an exit for the entry that still waits", fifo, steps, two_entries,
     "2 s 0/2@120, 2 t 0/1@120, 2 x 1/0@120, lists nothing, holds 2, 1 s 120>120 x 2=0",
     when_s_fills([](Host& h) { h.leave("x", "t", none, 130); })},
    // The purchase that the notice calls is larger than what is held. The exit has its turn before it all the same.
    // "1 a 0/-2@110, 2 s 1/0@120, 2 x 1/0@120, 3 n 0/3@130, holds 3"
    {"a purchase while an exit of the short position still waits", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", -2);
        if (bar != 1) return;
        h.names.insert("x");
        h.strategy_exit("x", "a", none, 110, none, none, none, 100, "", 1);
        plain(h, "s", 1);
    }, "1 a 0/-2@110, 2 s 1/0@120, 2 x 1/0@120, 2 n 0/3@120, holds 3, -1 a 110>120 s 2=-10, -1 a 110>120 x 2=-10",
     when_s_fills([](Host& h) { plain(h, "n", 3); })},
};
} // namespace

int main() { return play(scenes); }
