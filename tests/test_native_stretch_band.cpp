// SPDX-License-Identifier: Apache-2.0
// How often a run asks in full whether nothing can happen on its next bar: of every order, of
// the money and of its limits.
//
// The answer holds between two prices, as long as nothing trades and no order comes or leaves.
// An order that goes to another price can only draw the two nearer together. So a program that
// sends its stop and its goal anew behind every bar has the question put once, and once more
// where a bar goes beyond the two prices.
//
// The work counters are part of the debug library.
#include "native_current_fixture.hpp"
#include <pineforge/order_action.hpp>

#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

using namespace r4_test;
using order_action::TradeWork;

namespace {

constexpr int kBars = 100;

// Counts on this thread while it stands.
struct Watch {
    TradeWork work;
    TradeWork* before = std::exchange(TradeWork::active, &work);
    ~Watch() { TradeWork::active = before; }
};

no::RequestHandle anew(Host& h, const no::RequestHandle& order, const no::Request& request) {
    const auto sent = h.replace(order, request);
    REQUIRE(sent.status == no::ReplaceStatus::Replaced && sent.successor);
    return *sent.successor;
}

// One unit is bought at the opening of the second bar. The call behind that bar sends a stop and
// a goal, `away(call)` from its price, and every later call sends both anew. No bar gets there:
// all go from 99.9 to 100.1, only the fiftieth goes up to `highest`.
template<class Away>
std::uint64_t asked(const char* name, double highest, const Away& away) {
    Host host;
    no::RequestHandle stop, goal;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) {
            put(h, tx(1));
            return;
        }
        REQUIRE(h.lots().size() == 1);
        auto below = flat("stop"), above = flat("goal");
        below.trigger = no::Stop{100 - away(h.calculations)};
        above.trigger = no::Limit{100 + away(h.calculations)};
        const bool first = h.calculations == 2;
        stop = first ? put(h, below) : anew(h, stop, below);
        goal = first ? put(h, above) : anew(h, goal, above);
    };
    std::vector<Bar> rows;
    for (int i = 0; i < kBars; ++i)
        rows.push_back({100, i == 49 ? highest : 100.1, 99.9, 100, 1, T + int64_t(i) * 60000});
    auto terms = spec(name);
    terms.event_retention = NativeEventRetention::Window;
    terms.close_execution = NativeCloseExecution::NextEligiblePoint;
    REQUIRE(host.configure_native(terms).status == NativeSetupStatus::Applied);
    Watch watch;
    host.run(rows.data(), kBars);
    completed(host);
    CHECK(host.calculations == kBars && host.lots().size() == 1 && host.rows().size() == 0);
    return watch.work.whole_questions;
}

// The two come behind the second bar, so the first question is the one for the third.
void once_while_they_only_move() {
    const auto wants = [](const char* name, std::uint64_t want, double highest, const auto& away) {
        const auto times = asked(name, highest, away);
        std::printf("%s: %d bars, asked in full %llu times, want %llu\n", name, kBars,
                    static_cast<unsigned long long>(times), static_cast<unsigned long long>(want));
        CHECK(times == want);
    };
    wants("the same prices", 1, 100.1, [](int) { return 1.0; });
    wants("two prices in turn", 1, 100.1, [](int call) { return call % 2 ? 1.1 : 1.0; });
    // From 99.7 and 100.3 they go out to 99 and 101 at the eleventh call.
    wants("a bar beyond the first prices", 2, 100.5, [](int call) { return call < 11 ? .3 : 1.0; });
}

} // namespace

int main() {
    test("once while they only move", once_while_they_only_move);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
