// SPDX-License-Identifier: Apache-2.0
#include "native_terms_fixture.hpp"

using namespace r4_test;

namespace {

struct OpeningHost : Host {
    void restore_order(no::RequestHandle handle) {
        auto& link = *as_native_consumer(execution_consumer()).orders_;
        auto saved = link.state();
        REQUIRE(saved.orders.size() == 1);
        link.cancel(handle.incarnation);
        REQUIRE(link.state().orders.empty());
        link.machine_.restore(std::move(saved));
    }
};

enum class Path { Submit, Restore, Replace };

void opening(no::OrderIntent intent, double units, double funds = 33, double fx = 1.1,
             double price = 30, Path path = Path::Submit) {
    OpeningHost host;
    auto setup = spec("opening-fx-tie");
    setup.initial_capital = funds;
    setup.initial_margin_fraction = 1;
    setup.account_fx = fx;
    setup.quantity_grid = 1;
    setup.price_tick = 1;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    no::RequestHandle handle{};
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        const no::Request order{intent, "open", "", no::Stop{30}};
        if (path == Path::Replace) {
            const auto prior = put(h, {no::Transact{1}, "open", "", no::Limit{28}});
            const auto result = h.replace(prior, order);
            REQUIRE(result.status == no::ReplaceStatus::Replaced && result.successor);
            handle = *result.successor;
        } else {
            handle = put(h, order);
        }
        if (path == Path::Restore) host.restore_order(handle);
    };
    run(host, setup, {29, price});
    completed(host);
    REQUIRE(host.calculations == 2);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const auto refusals = events<no::MatchRejectedEvent>(host);
    CHECK(host.native_working_requests().empty());
    if (price == 31) {
        CHECK(fills.empty());
        REQUIRE(refusals.size() == 1);
        CHECK(refusals.front().handle() == handle);
        CHECK(refusals.front().reason == no::MatchRejectReason::InitialMargin);
        CHECK(host.physical_position().signed_units == 0);
        return;
    }
    CHECK(refusals.empty());
    REQUIRE(fills.size() == 1);
    const auto& fill = fills.front();
    CHECK(fill.handle() == handle);
    CHECK(fill.interval_index() == 1 && fill.cursor.point.path_phase == NativePathPhase::Open);
    CHECK(fill.resolved_price == 30 && fill.opened_units == units);
    CHECK(host.physical_position().signed_units == units);
}

} // namespace

int main() {
    // On either side r(r(33 / 1.1) / 1) = 30. A fill at 30 fits, 31 does not.
    // But (30 * 1.1) / 1.1 = 29.999999999999996. Halving both funds and
    // rate gives the same error. For two units r(r(66 / 1.1) / 2) = 30.
    test("buy at the ceiling", [] { opening(no::Transact{1}, 1); });
    test("sell at the ceiling", [] { opening(no::Transact{-1}, -1); });
    test("rate below one", [] { opening(no::Transact{1}, 1, 16.5, .55); });
    test("identity rate", [] { opening(no::Transact{1}, 1, 30, 1); });
    test("two units", [] { opening(no::Transact{2}, 2, 66); });
    test("one tick above", [] { opening(no::Transact{1}, 1, 33, 1.1, 31); });
    test("restored stop", [] { opening(no::Transact{1}, 1, 33, 1.1, 30, Path::Restore); });
    test("replacement stop", [] { opening(no::Transact{1}, 1, 33, 1.1, 30, Path::Replace); });
    // Both budgets buy 33 / (29 * 1.1) = 1.03 units at the call, cut to one.
    constexpr auto call = no::SizeTime::AtAcceptance;
    test("cash at acceptance", [] { opening(no::Sized{no::Side::Long, no::CashValue{33}, call}, 1); });
    test("equity at acceptance", [] { opening(no::Sized{no::Side::Long, no::EquityFraction{1}, call}, 1); });
    return failures == 0 ? 0 : 1;
}
