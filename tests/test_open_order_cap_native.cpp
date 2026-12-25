// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"
#include <pineforge/run_failure.hpp>

#include <string>

using namespace r4_test;

namespace {

NativeRunSpec settings() {
    auto s = spec("native-order-cap");
    s.initial_capital = 1000;
    s.price_tick = 1;
    return s;
}

no::Request bid(double price) {
    return {no::Transact{1}, "bid", "", no::Limit{price}};
}

void capped(Host& host) {
    auto s = settings();
    s.max_unfilled_orders = 1;
    run(host, s, {100});
}

void expect_overflow(const Host& host) {
    CHECK(host.native_state().kind == NativeLifecycleKind::Failed);
    CHECK(std::string(run_failure_code_of(host)) == "max_unfilled_orders_exceeded");
    CHECK(std::string(run_failure_args_of(host)) == "{\"count\":2,\"limit\":1}");
}

} // namespace

int main() {
    test("second resting bid exceeds the host limit", [] {
        Host host;
        host.calculation = [](Host& h) {
            put(h, bid(90));
            put(h, bid(89));
        };
        capped(host);
        expect_overflow(host);
    });
    test("replacement uses the original slot", [] {
        Host host;
        host.calculation = [](Host& h) {
            const auto first = put(h, bid(90));
            const auto result = h.replace(first, bid(89));
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
            CHECK(!h.native_working_request(first));
            CHECK(h.native_working_request(*result.successor).has_value());
        };
        capped(host);
        completed(host);
        CHECK(host.native_working_requests().size() == 1);
    });
    test("a fill at the current price frees the slot", [] {
        Host host;
        host.calculation = [](Host& h) {
            const auto market = put(h, tx(1));
            r4_test::apply(h, market);
            put(h, bid(90));
        };
        capped(host);
        completed(host);
        CHECK(host.physical_position().signed_units == 1);
        CHECK(host.native_working_requests().size() == 1);
    });
    // Nothing is held, so the close ends without a trade, and it stands nowhere any more.
    test("a close of nothing at the current price frees the slot", [] {
        Host host;
        host.calculation = [](Host& h) {
            const auto close = put(h, flat());
            CHECK(std::holds_alternative<no::NoEffectEvent>(h.execute_current(command(close))));
            put(h, bid(90));
        };
        capped(host);
        completed(host);
        CHECK(host.native_working_requests().size() == 1);
    });
    test("cancelling a bid frees the slot", [] {
        Host host;
        host.calculation = [](Host& h) {
            const auto first = put(h, bid(90));
            REQUIRE(h.cancel(first).status == no::CancelStatus::Cancelled);
            put(h, bid(89));
        };
        capped(host);
        completed(host);
        CHECK(host.native_working_requests().size() == 1);
    });
    test("a child waiting for its parent uses no slot", [] {
        Host host;
        host.calculation = [](Host& h) {
            const auto parent = put(h, bid(90));
            no::Request child{no::Reduce{no::OwnerOpenedUnits{}}, "exit", "", no::Stop{80}};
            child.owner = no::WaitForApplied{parent};
            put(h, child);
        };
        capped(host);
        completed(host);
        CHECK(host.native_working_requests().size() == 2);
    });
    test("a price waiting for its size uses a slot", [] {
        Host host;
        host.calculation = [](Host& h) {
            put(h, {no::Sized{no::Side::Long, no::CashValue{90}, no::SizeTime::AtMatch},
                    "sized", "", no::Limit{90}});
            put(h, bid(89));
        };
        capped(host);
        expect_overflow(host);
    });
    test("the default admits both bids", [] {
        Host host;
        host.calculation = [](Host& h) {
            put(h, bid(90));
            put(h, bid(89));
        };
        run(host, settings(), {100});
        completed(host);
        REQUIRE(host.native_state().spec);
        CHECK(host.native_state().spec->max_unfilled_orders == 100000);
        CHECK(host.native_working_requests().size() == 2);
    });
    test("catching the default limit's error does not keep the run going", [] {
        Host host;
        bool caught = false;
        host.calculation = [&](Host& h) {
            for (int i = 0; i < 100000; ++i) put(h, bid(90));
            try {
                h.submit(bid(90));
            } catch (const std::runtime_error&) {
                caught = true;
            }
        };
        run(host, settings(), {100});
        CHECK(caught);
        CHECK(host.native_state().kind == NativeLifecycleKind::Failed);
        CHECK(std::string(run_failure_code_of(host)) == "max_unfilled_orders_exceeded");
        CHECK(std::string(run_failure_args_of(host)) == "{\"count\":100001,\"limit\":100000}");
    });
    return failures == 0 ? 0 : 1;
}
