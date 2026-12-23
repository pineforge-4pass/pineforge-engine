// SPDX-License-Identifier: Apache-2.0
// A batch brings the opening of a bar and its calculation in one go. So a script's host
// is called at the opening only in runs that have work there: one that calculates behind
// fills or at every tick of the history, and one with smaller bars. In every other run
// nobody is called, and nothing else tells such a run from one that is called there: the
// digest behind each bar is the same. A script that turns to calculating behind fills in
// the middle of its run is called from the next bar on.
// The same holds for its inputs. Behind the first one only runs with larger or smaller bars
// or with requests have work there, also with a request that comes in the middle of the run.
#include "../src/native_execution_consumer.hpp"

#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;

constexpr int bars = 600, never = -1;

struct Script final : source::PineStrategyHost {
    Script(const source::PineStrategyConfig& config, bool asks, int turns = never, int requests = never)
        : asks_for_the_call(asks), turns_at(turns), requests_at(requests) {
        configure_pine_strategy(config);
        set_broker_state_hash_recording(true);
    }

    void on_source_bar(const Bar& bar) override {
        auto& driver = NativeExecutionConsumer::bound(*this);
        // This is what the driver asks before it calls the host at an input.
        inputs_without_call += !driver.hears_input();
        if (asks_for_the_call) {
            declare_native_bar_open_hook(true);
            driver.declare_hook(NativeExecutionConsumer::HostHook::Input, true);
        }
        if (pine_bar_index() == turns_at) config_.calc_on_order_fills = true;
        if (pine_bar_index() == requests_at) register_security_eval(0, "5", "1", false, false);
        if (pine_bar_index() % 20 == 3) strategy_entry("L", true);
        strategy_exit("X", "L", bar.close + 4, bar.close - 4);
    }

    std::uint64_t openings() const { return NativeExecutionConsumer::bound(*this).opening_calls(); }
    const std::vector<std::uint64_t>& digests() const { return broker_state_hashes_; }

    const bool asks_for_the_call;
    const int turns_at, requests_at;
    std::uint64_t inputs_without_call = 0;
};

std::vector<Bar> tape() {
    std::vector<Bar> made;
    for (int i = 0; i < bars; ++i) {
        const double open = 100 + i % 9, close = 100 + (i + 1) % 9;
        made.push_back({open, (open > close ? open : close) + 1, (open < close ? open : close) - 1, close,
                        10, 1704067200000LL + i * std::int64_t{60000}});
    }
    return made;
}

int failures = 0;

void expect(const char* row, const char* what, std::uint64_t got, std::uint64_t expected) {
    if (got == expected) return;
    ++failures;
    std::printf("FAIL %s: %s %llu, expected %llu\n", row, what, static_cast<unsigned long long>(got),
                static_cast<unsigned long long>(expected));
}

void ran(const char* row, const Script& script) {
    if (script.last_error().empty() && script.trade_count() > 0) return;
    ++failures;
    std::printf("NOT COMPARED %s: %d trades, error '%s'\n", row, script.trade_count(),
                script.last_error().c_str());
}

void nobody_is_called() {
    const auto input = tape();
    Script plain({}, false), called({}, true);
    plain.run(input.data(), bars);
    called.run(input.data(), bars);
    ran("a plain run", plain);
    ran("a run that asks for the call", called);
    expect("a plain run", "calls at an opening", plain.openings(), 0);
    // The first calculation asks for them, so the first bar has none.
    expect("a run that asks for the call", "calls at an opening", called.openings(), bars - 1);
    // The first input switches them off, ahead of the first calculation.
    expect("a plain run", "calculations without calls at inputs", plain.inputs_without_call, bars);
    expect("a run that asks for the call", "calculations without calls at inputs", called.inputs_without_call, 1);
    expect("both runs", "trades", plain.trade_count(), called.trade_count());
    expect("a plain run", "digests", plain.digests().size(), bars);
    std::uint64_t other = 0;
    for (std::size_t i = 0; i < plain.digests().size() && i < called.digests().size(); ++i)
        other += plain.digests()[i] != called.digests()[i];
    expect("both runs", "bars with another digest", other, 0);
}

void runs_with_work() {
    const auto input = tape();
    source::PineStrategyConfig behind_fills, every_tick;
    behind_fills.calc_on_order_fills = true;
    every_tick.calc_on_every_history_tick = true;
    Script fills(behind_fills, false), ticks(every_tick, false), smaller({}, false), turned({}, false, 300);
    fills.run(input.data(), bars);
    ticks.run(input.data(), bars);
    smaller.run(input.data(), bars, "1", "5", true, 4, MagnifierDistribution::ENDPOINTS);
    turned.run(input.data(), bars);
    ran("calculated behind fills", fills);
    ran("calculated at every tick", ticks);
    ran("smaller bars", smaller);
    ran("turned at bar 300", turned);
    expect("calculated behind fills", "calls at an opening", fills.openings(), bars);
    expect("calculated at every tick", "calls at an opening", ticks.openings(), bars);
    expect("smaller bars", "calls at an opening", smaller.openings(), bars / 5);
    expect("turned at bar 300", "calls at an opening", turned.openings(), bars - 301);

    Script larger({}, false), requests({}, false, never, 300);
    larger.run(input.data(), bars, "1", "5");
    requests.run(input.data(), bars);
    ran("larger bars", larger);
    ran("a request at bar 300", requests);
    expect("smaller bars", "calculations without calls at inputs", smaller.inputs_without_call, 0);
    expect("larger bars", "calculations without calls at inputs", larger.inputs_without_call, 0);
    expect("a request at bar 300", "calculations without calls at inputs", requests.inputs_without_call, 301);
}
} // namespace

int main() {
    nobody_is_called();
    runs_with_work();
    return failures ? 1 : 0;
}
