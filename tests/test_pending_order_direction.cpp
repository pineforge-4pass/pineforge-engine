// SPDX-License-Identifier: Apache-2.0
#include "entry_amount_fixture.hpp"

#include <pineforge/run_failure.hpp>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace entry_amount;

enum class Call { Entry, Order };

struct Row {
    const char* name;
    int at;
    Call call;
    const char* id;
    bool buy;
    double limit, stop;
    bool armed;
};

// The levels are synthetic. Only the side changes on the second call.
// The buy limit is still waiting when the entry changes to a sell.
constexpr Row limit{"working limit", 34, Call::Entry, "X", true, 95, missing, false};
// Cross the sell stop without reaching the limit, then request a buy.
constexpr Row armed{"armed stop-limit", 12, Call::Order, "Y", false, 104, 97, true};
// Stay below the buy stop so the order is still unarmed when the side changes.
constexpr Row unarmed{"unarmed stop-limit", 23, Call::Entry, "Z", true, 95, 105, false};
// The same refusal applies at market. The timing is derived,
// not measured here. Both calls must precede the next price.
constexpr Row market{"market", 2, Call::Entry, "M", false, missing, missing, false};

struct Script final : Host {
    Script(const Row& row, bool flip) : Host(Amount::Fixed), row(row), flip(flip) {}

    void send(bool buy) {
        // Both calls use four units and the same ID, prices and group.
        if (row.call == Call::Entry)
            strategy_entry(row.id, buy, row.limit, row.stop, 4);
        else
            strategy_order(row.id, buy, 4, row.limit, row.stop);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == row.at - (std::isfinite(row.limit) ? 1 : 0)) send(row.buy);
        if (last_bar != row.at) return;
        count = link_.standing_orders([&](const source::OrderLink::StandingOrder& order) {
            pending = order.id == row.id && order.buy == row.buy && order.units == 4
                   && order.armed == row.armed;
            return true;
        });
        if (!flip) strategy_order("peer", row.buy, 4, row.limit);
        send(flip ? !row.buy : row.buy);
        returned = true;
    }

    bool play() {
        std::vector<Bar> bars;
        for (int i = 0; i <= row.at + 1; ++i) bars.push_back(flat(i, 100));
        if (row.armed) bars[row.at] = bar(row.at, 100, 100, 96, 100);
        if (!flip) bars.back() = flat(row.at + 1, row.limit);
        const bool done = completed(bars);
        if (count != 1 || !pending) {
            std::cerr << "NOT COMPARED " << row.name << ": pending " << count
                      << "/1, matching side, size and arming " << pending << "/1, error '"
                      << last_error() << "'\n";
            return false;
        }
        return flip ? stopped() : kept(done);
    }

    bool stopped() const;
    bool kept(bool done) const;

    const Row& row;
    bool flip;
    int count = -1;
    bool pending = false, returned = false;
};

bool Script::kept(bool done) const {
    // Rule 5: a same-side repeat keeps its place and arming. The return to
    // 104 never touches 97 again, so rearming from scratch cannot fill Y.
    if (!done || !returned || fills.size() != 2) {
        std::cerr << "NOT COMPARED same-side " << row.name << ": completed " << done
                  << "/1, returned " << returned << "/1, fills " << fills.size()
                  << "/2, error '" << last_error() << "'/''\n";
        return false;
    }
    if (fills[0].id == row.id && fills[1].id == "peer"
        && fills[0].bar == row.at + 1 && fills[1].bar == row.at + 1) return true;
    std::cerr << "FAIL same-side " << row.name << ": expected " << row.id << " then peer on "
              << row.at + 1 << ", got " << fills[0].id << " on " << fills[0].bar
              << " then " << fills[1].id << " on " << fills[1].bar << '\n';
    return false;
}

bool Script::stopped() const {
    // RE10028 must stop the run at the call that changes direction.
    // Check the exact message, including the bar, function, ID and both sides.
    const std::string function = row.call == Call::Entry ? "strategy.entry" : "strategy.order";
    const auto old_side = row.buy ? "long" : "short";
    const auto new_side = row.buy ? "short" : "long";
    const auto message = "Error on bar " + std::to_string(row.at) + ": The '" + function
        + "' call already generated an order with the '" + row.id + "' ID in the '" + old_side
        + "' direction, which cannot be changed to '" + new_side + "'. Cancel the existing '"
        + row.id + "' order and create a new order in the desired direction, or specify a "
          "different 'id' for the '" + new_side + "' order.";
    const auto args = "{\"argument\":\"RE10028\",\"function\":\"" + function
        + "\",\"rule\":\"unsupported_combination\"}";
    const std::string code = pineforge::run_failure_code_of(*this);
    const std::string actual = pineforge::run_failure_args_of(*this);
    // No TradingView reading covers a waiting order's id called again for the other side (stop the script, replace the order, or keep both); probe row.
    if (!returned && last_bar == row.at && last_run_status() == 1
        && native_state().kind == NativeLifecycleKind::Failed && fills.empty()
        && code == "pine_invalid_argument" && actual == args && last_error() == message)
        return true;
    std::cerr << "FAIL " << row.name << ": returned " << returned << "/0, last bar "
              << last_bar << '/' << row.at << ", status " << last_run_status()
              << "/1, fills " << fills.size() << "/0, expected pine_invalid_argument "
              << args << ": " << message << ", got " << code << ' ' << actual
              << ": " << last_error() << '\n';
    return false;
}
} // namespace

int main() {
    bool ok = Script(limit, true).play();
    ok &= Script(armed, true).play();
    ok &= Script(unarmed, true).play();
    ok &= Script(market, true).play();
    ok &= Script(limit, false).play();
    ok &= Script(armed, false).play();
    return ok ? 0 : 1;
}
