// SPDX-License-Identifier: Apache-2.0
// What the journal does when closes that were sent anew meet their lots, counted in steps
// instead of seconds.
//
// The program holds one unit for each of its stops and sends all of them anew at every
// calculation. No price reaches them. At the first price of the next bar each is bound to
// the position, in the order of the calls: with an event of its own, or without one if it
// kept its lots across the replace. That is one step of the journal on each bar, for 3 stops
// as for 30.
//
// Only a library built with assertions counts the steps.
#include "native_current_fixture.hpp"
#include <pineforge/order_action.hpp>

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

using namespace r4_test;
using order_action::TradeWork;

namespace {

// Counts on this thread while it stands.
struct Watch {
    TradeWork work;
    TradeWork* before = std::exchange(TradeWork::active, &work);
    ~Watch() { TradeWork::active = before; }
};

// So few that the run, which keeps every event, keeps them in memory.
constexpr int kBars = 24;

// The journal's steps between the end of a calculation and the next one, on all bars that
// begin with stops sent on the bar before: one for all binds of a bar.
void one_step_a_bar(int stops, bool keep_lots) {
    Host host;
    no::ReplaceOptions options;
    options.keep_binding = keep_lots;
    std::vector<no::RequestHandle> orders;
    std::uint64_t steps = 0, called = 0;
    int bars = 0;
    Watch watch;
    host.calculation = [&](Host& h) {
        if (h.calculations > 2) {
            steps += std::exchange(watch.work.journal_steps, 0);
            ++bars;
        }
        auto stop = reduce(1, "stop");
        stop.trigger = no::Stop{50.0 + h.calculations % 2};
        if (h.calculations == 1) put(h, tx(stops));
        if (h.calculations == 2)
            for (int i = 0; i < stops; ++i) orders.push_back(put(h, stop));
        for (std::size_t i = 0; h.calculations > 2 && i < orders.size(); ++i) {
            const auto result = h.replace(orders[i], stop, options);
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
            orders[i] = *result.successor;
        }
        called += std::exchange(watch.work.journal_steps, 0);
    };
    std::vector<Bar> rows;
    for (int i = 0; i < kBars; ++i) rows.push_back({100, 100, 100, 100, 1, T + int64_t(i) * 60000});
    REQUIRE(host.configure_native(spec("closes-bound-once")).status == NativeSetupStatus::Applied);
    host.run(rows.data(), kBars);
    completed(host);
    REQUIRE(bars == kBars - 2);

    // The first time each has an event. Later it has one if it did not keep its lots. The
    // numbers of a bar follow each other in the order of the queue.
    const auto binds = events<no::CloseBoundEvent>(host);
    REQUIRE(binds.size() == static_cast<std::size_t>(stops) * (keep_lots ? 1 : bars));
    int gaps = 0, out_of_order = 0, elsewhere = 0;
    for (std::size_t i = 0; i < binds.size(); ++i) {
        const auto* close = std::get_if<no::BookClose>(&binds[i].after);
        elsewhere += !close || close->binding_event.ordinal != binds[i].ordinal
            || close->cycle != binds[i].cycle;
        if (i % stops == 0) continue;
        gaps += binds[i].ordinal != binds[i - 1].ordinal + 1;
        out_of_order += binds[i].definition->handle.incarnation
            <= binds[i - 1].definition->handle.incarnation;
    }
    CHECK(!gaps && !out_of_order && !elsewhere);
    std::printf("%d stops%s: %llu steps for the binds of %d bars, want one a bar\n", stops,
                keep_lots ? " that keep their lots" : "", static_cast<unsigned long long>(steps), bars);
    // Each call is a step as well. A library that counts none of them counts no bind either.
    CHECK(steps == (called ? static_cast<std::uint64_t>(bars) : 0));
}

void one_step_however_many() {
    for (const bool keep_lots : {false, true})
        for (const int stops : {3, 30}) one_step_a_bar(stops, keep_lots);
}

} // namespace

int main() {
    test("one step however many", one_step_however_many);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
