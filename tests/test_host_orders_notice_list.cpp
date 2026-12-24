// SPDX-License-Identifier: Apache-2.0
// The host hears of a fill, and other orders of the script are due at the same price. Whatever has not had its
// turn still waits: the script's list has it, in the order of the queue, and so has the host's. A cancel takes it
// away and leaves its row in the journal. What has traded, or has ended without a trade, is in neither list.
#include "host_order_scenes.hpp"

#include <pineforge/pending_order_mirror.hpp>

namespace {
using namespace host_order_scenes;

// The script's list: the units of each row, a sale below zero, and for an order that can open what it will open.
void waits(Host& h) {
    std::ostringstream rows;
    for (int i = 0; i < h.pending_order_count(); ++i) {
        pf_pending_order_v1_t row{};
        double opens = none;
        int close_only = 0, partition = 0;
        h.observe_pending_copy_v1(i, &row);
        rows << ' ' << h.name(row.id);
        if (row.qty == row.qty) rows << ' ' << (row.is_long ? row.qty : -row.qty);
        else rows << " without units";
        if (h.probe_fill_qty(i, 0, &opens, &close_only, &partition) == 0) rows << " opens " << opens;
    }
    h.note("waits", rows.str().empty() ? " nothing" : rows.str());
}
void both_lists(Host& h, const std::string&) {
    waits(h);
    h.list();
}
void plain(Host& h, const char* id, double units, double stop = none) {
    h.names.insert(id);
    h.strategy_order(id, units > 0, units > 0 ? units : -units, none, stop);
}

const std::vector<Scene> scenes{
    // Two purchases at market and a stop that the opening has passed, between two limits far away.
    {"three orders at one price, between two that go on waiting", fifo, steps, [](Host& h, int bar) {
        if (bar != 1) return;
        h.enter("far", 1, 1);
        h.enter("s", 2);
        h.enter("t", 1);
        h.enter("u", 1, none, 115);
        h.enter("late", 1, 2);
    }, "2 s 0/2@120, waits far 1 opens 1 t 1 opens 1 u 1 opens 1 late 1 opens 1, lists far t u late, "
       "2 t 0/1@120, waits far 1 opens 1 u 1 opens 1 late 1 opens 1, lists far u late, "
       "2 u 0/1@120, waits far 1 opens 1 late 1 opens 1, lists far late, holds 4", both_lists},
    // The sale at market trades ahead of the two stops, and of these the one that is harder to reach goes first. Each
    // row says at every fill what the order opens at its turn.
    {"two stops behind a sale at market, called in another order", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) plain(h, "held", 3);
        if (bar != 1) return;
        plain(h, "t", -3, 130);
        plain(h, "s", -2);
        plain(h, "r", -3, 125);
        plain(h, "a", 1);
    }, "1 held 0/3@110, waits nothing, 2 a 0/1@120, waits t -3 opens 3 s -2 opens 0 r -3 opens 1, "
       "2 s 2/0@120, waits t -3 opens 3 r -3 opens 1, 2 r 2/-1@120, waits t -3 opens 3, 2 t 0/-3@120, waits nothing, "
       "holds -4, 2 held 110>120 s 2=20, 1 held 110>120 r 2=10, 1 a 120>120 r 2=0",
     [](Host& h, const std::string&) { waits(h); }},
    // At 110 there is money for `t`, at 120 there isn't.
    {"one that ends at its turn without a trade", fifo, steps, [](Host& h, int bar) {
        if (bar == 1) { h.enter("s", 2); h.enter("t", 9000); h.enter("v", 1); }
    }, "2 s 0/2@120, waits t 9000 opens 9000 v 1 opens 1, lists t v, 2 v 0/1@120, waits nothing, lists nothing, "
       "holds 3", both_lists},
    {"the second is cancelled", fifo, steps, [](Host& h, int bar) {
        if (bar == 1) { h.enter("s", 2); h.enter("t", 1); h.sent["t"]; } // so the log says how it has ended
    }, "2 s 0/2@120, waits t 1 opens 1, waits nothing, t cancelled, holds 2",
     [](Host& h, const std::string& filled) {
        if (filled != "s") return;
        waits(h);
        h.strategy_cancel("t");
        waits(h);
    }},
    // `a` has traded on this day, so the limit is reached as soon as it is declared. Its close waits for the opening.
    {"all are cancelled, but not the account's close at a limit", fifo, steps, [](Host& h, int bar) {
        if (bar == 0) h.enter("a", 10);
        if (bar != 2) return;
        h.enter("w", 1);
        h.enter("t", 1);
        h.sent["t"];
        h.set_pine_risk_max_intraday_filled_orders(1);
    }, "1 a 0/10@110, 3 w 0/1@130, waits t 1 opens 1 close -10, waits close -10, 3 close 10/0@130, t cancelled, "
       "holds 1, 10 a 110>130 close 3=200",
     [](Host& h, const std::string& filled) {
        if (filled != "w") return;
        waits(h);
        h.strategy_cancel_all();
        waits(h);
    }},
    // A fill reaches a limit. The account makes the close behind the last order of that price, for all that is held by
    // then. 1.16.0 prints for the first: "1 s 0/1@110 { __intraday_cap_close__ +nan }; 1  1/0@110 { }".
    {"the one filled order of a day", fifo, steps, [](Host& h, int bar) {
        if (bar != 0) return;
        h.set_pine_risk_max_intraday_filled_orders(1);
        h.enter("s", 1);
    }, "1 s 0/1@110, waits close without units, 1 close 1/0@110, waits nothing, holds 0, 1 s 110>110 close 1=0",
     [](Host& h, const std::string&) { waits(h); }},
    {"a close that brings the largest drawdown", fifo, falls, [](Host& h, int bar) {
        if (bar == 0) { h.set_pine_risk_max_drawdown(20, false); h.enter("a", 2); }
        if (bar == 3) plain(h, "b", -1);
    }, "1 a 0/2@110, waits nothing, 4 b 1/0@95, waits close without units, 4 close 1/0@95, waits nothing, holds 0, "
       "1 a 110>95 b 4=-15, 1 a 110>95 close 4=-15",
     [](Host& h, const std::string&) { waits(h); }},
};
} // namespace

int main() { return play(scenes); }
