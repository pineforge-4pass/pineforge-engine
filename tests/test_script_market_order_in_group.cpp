// SPDX-License-Identifier: Apache-2.0
// "A script's market orders are in none" of the groups (docs/order-machine.md,
// "Groups"), also when the script names one. The market order's fill leaves the
// stop and the limit of that group alone, and those two still belong together.
// A program's market order is a member: test_native_market_group_member.cpp.
#include "entry_amount_fixture.hpp"

namespace {
using namespace entry_amount;
constexpr int cancel = 1, reduce = 2;

// Two units are held. A stop for two, a limit for three and a market order for
// two are sent in one group, all against the position.
class Script final : public Host {
public:
    Script(bool buy, int kind) : Host(Amount::Fixed), buy(buy), kind(kind) {}
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("lot", buy, missing, missing, 2);
        if (last_bar == 1) {
            strategy_order("stop", !buy, 2, missing, buy ? 96 : 104, "g", kind);
            strategy_order("limit", !buy, 3, buy ? 104 : 96, missing, "g", kind);
            strategy_order("market", !buy, 2, missing, missing, "g", kind);
        }
        if (last_bar == 2) waiting = pending_order_count();
    }
    const bool buy;
    const int kind;
    int waiting = -1;
};

bool check(bool buy, int kind) {
    const double side = buy ? 1 : -1;
    Script s(buy, kind);
    const bool complete = s.completed({flat(0, 100), flat(1, 100), flat(2, 100),
                                       flat(3, 100 - side * 4), flat(4, 100 + side * 4)});
    // Bar 2: the market order closes the two units, and both others still wait.
    const auto* market = s.only_fill("market");
    const bool alone = market && market->bar == 2 && market->closed == 2 && market->opened == 0
        && s.waiting == 2;
    // Bar 3: the stop opens two units on the other side. It ends the limit, or
    // lowers it from three units to one, which trades on bar 4.
    const auto* stop = s.only_fill("stop");
    const auto* limit = s.only_fill("limit");
    const bool together = stop && stop->bar == 3 && stop->opened == -side * 2
        && (kind == cancel ? !limit : limit && limit->bar == 4 && limit->opened == -side);
    const double held = -side * (kind == cancel ? 2 : 3);
    const bool ok = complete && alone && together && s.live_position_size() == held
        && s.pending_order_count() == 0;
    std::printf("%s market order in a %s group, %s: waiting %d of 2, held %g of %g\n",
                ok ? "PASS" : "FAIL", kind == cancel ? "cancel" : "reduce", buy ? "long" : "short",
                s.waiting, s.live_position_size(), held);
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (const bool buy : {true, false})
        for (const int kind : {cancel, reduce}) ok &= check(buy, kind);
    return ok ? 0 : 1;
}
