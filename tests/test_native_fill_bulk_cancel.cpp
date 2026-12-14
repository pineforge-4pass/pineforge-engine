#include "native_current_fixture.hpp"

using namespace r4_test;

namespace {

template <class Cancel>
void cancel_during_fill(Cancel cancel) {
    Host host;
    no::RequestHandle first, peer;
    host.beginning = [&](Host& h) {
        // Both requests reach the opening price. Queue order gives the
        // first request its fill before the host withdraws the other.
        first = put(h, tx(1.0, "first"));
        peer = put(h, no::Request{no::Transact{2.0}, "peer", "withdraw"});
    };
    host.notification = [&](Host& h, const no::ExecutionAppliedEvent& fill) {
        if (fill.definition->handle != first) return;
        CHECK(cancel(h) == 1);
        CHECK(h.native_working_requests().empty());
    };

    run(host, spec("fill-bulk-cancel"), {100.0});
    completed(host);
    CHECK(host.physical_position().signed_units == 1.0);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto cancelled = events<no::CancelledEvent>(host);
    CHECK(fills.size() == 1);
    REQUIRE(!fills.empty());
    CHECK(fills.front().definition->handle == first);
    CHECK(fills.front().resolved_price == 100.0);
    REQUIRE(cancelled.size() == 1);
    CHECK(cancelled.front().handle() == peer);
    CHECK(cancelled.front().reason == no::CancelReason::User);
    CHECK(cancelled.front().ordinal > fills.front().ordinal);
}

} // namespace

int main() {
    test("cancel all during a fill", [] {
        cancel_during_fill([](Host& h) { return h.cancel_all(); });
    });
    test("cancel by comment during a fill", [] {
        cancel_during_fill([](Host& h) {
            CHECK(h.cancel_where("peer") == 0);
            return h.cancel_where("withdraw");
        });
    });
    test("cancel by label during a fill", [] {
        cancel_during_fill([](Host& h) {
            CHECK(h.cancel_where("withdraw", NativeRequestField::Label) == 0);
            return h.cancel_where("peer", NativeRequestField::Label);
        });
    });
    return failures == 0 ? 0 : 1;
}
