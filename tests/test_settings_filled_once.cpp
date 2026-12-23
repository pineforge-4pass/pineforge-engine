// SPDX-License-Identifier: Apache-2.0
// What an order call needs to know of the declaration is worked out when a run takes the
// declaration, not for every bar. A thousand bars on which the script sends nothing fill
// the settings once, behind the first calculation. A host that writes another declaration
// in the middle of its run has that one taken too, ahead of the next bar.
//
// The script leaves a mark in the settings, in a number that only an entry reads. Whoever
// fills them takes the mark away, so a bar that finds it gone counts one filling.
#include "../src/source/order_link_run.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace pineforge::source {
struct OrderLinkTest {
    static pine::orders::Settings& settings(OrderLink& link) { return link.run_->settings; }
};
} // namespace pineforge::source

namespace {
using namespace pineforge;

constexpr int bars = 1000;
constexpr int another_slippage = 3;

struct Quiet final : source::PineStrategyHost {
    explicit Quiet(int bar) : declares_at(bar) { configure_pine_strategy({}); }

    void on_source_bar(const Bar&) override {
        ++calculations;
        auto& settings = source::OrderLinkTest::settings(link_);
        constexpr std::size_t mark = 12345;
        // The first calculation still stands on what the run began with.
        if (pine_bar_index() > 0 && settings.entries != mark) ++filled;
        settings.entries = mark;
        slippage = settings.slippage;
        if (pine_bar_index() == declares_at) config_.slippage = another_slippage;
        if (pine_bar_index() == declares_at + 1) slippage_behind = settings.slippage;
    }

    const int declares_at;
    int calculations = 0, filled = 0;
    double slippage = -1, slippage_behind = -1;
};

bool check(const char* what, int declares_at, int filled, double slippage) {
    std::vector<Bar> tape;
    for (int i = 0; i < bars; ++i) {
        const double open = 100 + i % 7, close = 100 + (i + 1) % 7;
        tape.push_back({open, (open > close ? open : close) + 1, (open < close ? open : close) - 1, close,
                        10, 1704067200000LL + i * std::int64_t{60000}});
    }
    Quiet host(declares_at);
    host.run(tape.data(), bars);
    if (host.calculations != bars) {
        std::printf("NOT COMPARED %s: %d of %d calculations, error '%s'\n", what, host.calculations, bars,
                    host.last_error().c_str());
        return false;
    }
    const bool taken = declares_at < 0 || host.slippage_behind == slippage;
    if (host.filled == filled && host.slippage == slippage && taken) return true;
    std::printf("FAIL %s: settings filled %d times, expected %d; slippage %g, one bar behind the change %g, "
                "expected %g\n", what, host.filled, filled, host.slippage, host.slippage_behind, slippage);
    return false;
}
} // namespace

int main() {
    const bool same = check("one declaration", -2, 1, 0);
    const bool other = check("another one at bar 500", 500, 2, another_slippage);
    return same && other ? 0 : 1;
}
