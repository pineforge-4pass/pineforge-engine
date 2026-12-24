// SPDX-License-Identifier: Apache-2.0
// An event adds its share to the run's digest where it is written. No event is read back
// for that or to let the window go, and a bar on which nothing was written has none to close.
// The run takes the sums over once for a call that can name an order, so neither for a cancel
// nor for closes that meet their lots, nor for a turn and its fill. The event of an order that
// is accepted or replaced, or of a close's binding, isn't even made if nobody reads it, however
// the order ends or gets its price. Neither are the two of a child that a fill arms, nor that of
// a fill in a program without a hook for it.
#include "../src/native_execution_consumer.hpp"
#include "native_current_fixture.hpp"
#include <pineforge/order_action.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

using namespace r4_test;
using order_action::TradeWork;

namespace {

// Plays so many bars alike and answers what the run has done for them.
TradeWork play(Host& host, int count, NativeCloseExecution closing) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) bars.push_back({100, 103, 98, 101, 1, T + int64_t(i) * 60000});
    auto setup = spec("events-written-once");
    setup.event_retention = NativeEventRetention::Window;
    setup.close_execution = closing;
    REQUIRE(host.configure_native(setup).status == NativeSetupStatus::Applied);
    TradeWork work;
    {
        struct Borrowed {
            TradeWork* before;
            ~Borrowed() { TradeWork::active = before; }
        } borrowed{std::exchange(TradeWork::active, &work)};
        host.run(bars.data(), count);
    }
    completed(host);
    CHECK(host.calculations == count);
    return work;
}

void send_anew(Host& h, no::RequestHandle& order, const no::Request& request,
               no::ReplaceOptions options = {}) {
    const auto sent = h.replace(order, request, options);
    REQUIRE(sent.status == no::ReplaceStatus::Replaced && sent.successor);
    order = *sent.successor;
}

// One order at a limit that no price reaches: sent anew at every bar, or left where it is.
TradeWork program(int count, bool anew) {
    Host host;
    no::RequestHandle order;
    host.calculation = [&](Host& h) {
        auto request = tx(1);
        request.trigger = no::Limit{50. + h.calculations % 7};
        if (h.calculations == 1) order = put(h, request);
        else if (anew) send_anew(h, order, request);
    };
    const auto work = play(host, count, NativeCloseExecution::AfterCalculation);
    CHECK(host.notified.empty());
    return work;
}

// A position with a stop and a target that no price reaches, both sent anew at every bar.
TradeWork two_closes(int count, bool keep_lots) {
    Host host;
    no::RequestHandle orders[2];
    no::ReplaceOptions options;
    options.keep_binding = keep_lots;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(1));
        if (h.calculations < 2) return;
        auto stop = flat("stop"), target = flat("target");
        stop.trigger = no::Stop{80. + h.calculations % 7};
        target.trigger = no::Limit{120. + h.calculations % 7};
        if (h.calculations == 2) {
            orders[0] = put(h, stop);
            orders[1] = put(h, target);
        } else {
            send_anew(h, orders[0], stop, options);
            send_anew(h, orders[1], target, options);
        }
    };
    const auto work = play(host, count, NativeCloseExecution::NextEligiblePoint);
    CHECK(host.notified.size() == 1);
    return work;
}

// A close and an entry at the market, sent at every bar and traded at the next opening. `heard`:
// the program has a hook for its fills.
TradeWork turns(int count, bool heard) {
    Host host;
    NativeExecutionConsumer::bound(host).declare_hook(NativeExecutionConsumer::HostHook::Applied, heard);
    host.calculation = [](Host& h) {
        if (h.calculations > 1) put(h, flat());
        put(h, tx(1));
    };
    const auto work = play(host, count, NativeCloseExecution::NextEligiblePoint);
    // One at the second bar, two at each bar behind it.
    CHECK(host.notified.size() == (heard ? 2 * std::size_t(count) - 3 : 0));
    return work;
}

// The same with a stop and a target, which get their prices from the entry's fill. No price
// reaches them, and the next bar cancels both.
TradeWork brackets(int count) {
    Host host;
    no::RequestHandle legs[2];
    host.calculation = [&](Host& h) {
        if (h.calculations > 1) {
            for (const auto& leg : legs) REQUIRE(h.cancel(leg).status == no::CancelStatus::Cancelled);
            put(h, flat());
        }
        no::Request child{no::Reduce{no::OwnerOpenedUnits{}}, "child", ""};
        child.owner = no::WaitForApplied{put(h, tx(1))};
        child.trigger = no::Stop{};
        child.anchor = no::FromOwnerFill{-50};
        legs[0] = put(h, child);
        child.trigger = no::Limit{};
        child.anchor = no::FromOwnerFill{50};
        legs[1] = put(h, child);
    };
    return play(host, count, NativeCloseExecution::NextEligiblePoint);
}

// An order at a limit that no price reaches: sent, sent anew and cancelled at every bar.
TradeWork cancels(int count) {
    Host host;
    host.calculation = [](Host& h) {
        auto request = tx(1);
        request.trigger = no::Limit{50};
        auto order = put(h, request);
        request.trigger = no::Limit{51};
        send_anew(h, order, request);
        REQUIRE(h.cancel(order).status == no::CancelStatus::Cancelled);
    };
    const auto work = play(host, count, NativeCloseExecution::NextEligiblePoint);
    CHECK(host.notified.empty());
    return work;
}

// An entry at every bar, whose notice sends two orders of one group. The first of them trades on
// the way of the same bar, which ends the other.
TradeWork pairs(int count) {
    Host host;
    host.calculation = [](Host& h) { put(h, tx(1)); };
    host.notification = [](Host& h, const no::ExecutionAppliedEvent&) {
        if (h.notified.size() % 2 == 0) return;
        auto near = tx(-1, "near"), far = tx(-1, "far");
        near.trigger = no::Stop{99};
        far.trigger = no::Limit{120};
        near.group = far.group = no::Member{1};
        put(h, near);
        put(h, far);
    };
    const auto work = play(host, count, NativeCloseExecution::NextEligiblePoint);
    CHECK(host.notified.size() == 2 * std::size_t(count - 1));
    return work;
}

} // namespace

int main() {
    for (const bool anew : {true, false})
        for (const int bars : {100, 400}) {
            const std::string name = std::to_string(bars)
                + (anew ? " bars, an order sent anew at each" : " bars, an order that stands");
            test(name.c_str(), [&] {
                const auto work = program(bars, anew);
                std::printf("%s: %llu events made, %llu read back, %llu windows closed\n", scenario,
                            static_cast<unsigned long long>(work.events_made),
                            static_cast<unsigned long long>(work.events_read),
                            static_cast<unsigned long long>(work.windows_closed));
                CHECK(work.events_made == 1); // the order was accepted
                CHECK(work.events_read == 0);
                CHECK(work.windows_closed == (anew ? std::uint64_t(bars) : 1u));
            });
        }
    for (const bool keep_lots : {false, true})
        test(keep_lots ? "two closes that keep their lots" : "two closes sent anew at each bar", [&] {
            const auto some = two_closes(100, keep_lots), more = two_closes(400, keep_lots);
            std::printf("%s: %llu events made and the sums taken over %llu times for 300 bars more\n", scenario,
                        static_cast<unsigned long long>(more.events_made - some.events_made),
                        static_cast<unsigned long long>(more.sums_taken - some.sums_taken));
            CHECK(more.events_made == some.events_made);
            CHECK(more.events_read == some.events_read);
            // One for each of the two calls.
            CHECK(more.sums_taken - some.sums_taken == 2 * 300);
        });
    for (const bool heard : {true, false})
        test(heard ? "a close and an entry at each bar" : "the same without a hook for the fills", [&] {
            const auto some = turns(100, heard), more = turns(400, heard);
            std::printf("%s: %llu events made and the sums taken over %llu times for 300 bars more\n", scenario,
                        static_cast<unsigned long long>(more.events_made - some.events_made),
                        static_cast<unsigned long long>(more.sums_taken - some.sums_taken));
            CHECK(more.events_made - some.events_made == (heard ? 2 * 300 : 0)); // the fills
            CHECK(more.sums_taken - some.sums_taken == 2 * 300); // the calls, none for a turn or a fill
        });
    test("a close and an entry with a stop and a target at each bar", [] {
        const auto some = brackets(100), more = brackets(400);
        std::printf("%s: %llu events made for 300 bars more\n", scenario,
                    static_cast<unsigned long long>(more.events_made - some.events_made));
        CHECK(more.events_made - some.events_made == (2 + 2) * 300); // two fills and two cancels
    });
    test("an order cancelled at each bar", [] {
        const auto some = cancels(100), more = cancels(400);
        std::printf("%s: %llu events made for 300 bars more\n", scenario,
                    static_cast<unsigned long long>(more.events_made - some.events_made));
        CHECK(more.events_made - some.events_made == 300); // the cancels
        CHECK(more.sums_taken - some.sums_taken == 2 * 300); // the order's two numbers
    });
    test("an order that its group ends at each bar", [] {
        const auto some = pairs(100), more = pairs(400);
        std::printf("%s: %llu events made for 300 bars more\n", scenario,
                    static_cast<unsigned long long>(more.events_made - some.events_made));
        CHECK(more.events_made - some.events_made == 3 * 300); // two fills and the order's end
    });
    std::printf("test_native_events_written_once: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
