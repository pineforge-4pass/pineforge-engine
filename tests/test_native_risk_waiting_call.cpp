#include "native_current_fixture.hpp"

#include <vector>

namespace {
using namespace r4_test;
using Kind = no::RiskLimitKind;
using Origin = no::RequestOrigin;

struct Book : Host {
    std::vector<no::MarginCallEvent> calls;

    Book() {
        calculation = [](Host& h) {
            if (h.calculations == 1) put(h, tx(10, "entry"));
        };
    }
    void on_native_margin_call(const no::MarginCallEvent& call) override {
        calls.push_back(call);
    }
};

NativeRunSpec setup(double fee = 0) {
    auto s = spec("risk-waiting-call", fee);
    s.initial_capital = 493;
    s.price_tick = 1;
    s.quantity_grid = 1;
    s.margin = NativeMarginModel{0, 0, 0.5, 0.5, 4};
    s.risk.emplace().action = NativeRiskAction::FlattenAndBlock;
    return s;
}

// Ten units at 100 need 500. Four times the 7 missing, or the 12 behind a fee
// of 5, make no whole unit of 50, so the entry brings no call. At 90 the loss
// of 100 and a shortage of 450 - 393 = 57 meet at one opening. At 91 the loss is
// 95 until the host sells the ten units and pays the other 5 before matching.
auto loss(Kind kind, bool sell_first) {
    struct Position : Book {
        bool sell_first = false;
        void on_native_bar_open(const Bar&, const NativeDecisionContext& ctx) override {
            if (sell_first && ctx.coordinate.interval_index == 1)
                r4_test::apply(*this, put(*this, flat("host sale")));
        }
    } host;
    host.sell_first = sell_first;
    auto s = setup(sell_first ? 5 : 0);
    auto& limit = kind == Kind::MaxIntradayLoss ? s.risk->max_intraday_loss : s.risk->max_drawdown;
    limit = NativeLossLimit{100, false};
    const double price = sell_first ? 91 : 90;
    run(host, s, {100, price});
    completed(host);

    const auto breaches = events<no::NativeRiskEvent>(host);
    REQUIRE(breaches.size() == 1);
    CHECK(breaches[0].kind == kind && breaches[0].observed == 100);
    CHECK(breaches[0].cursor.point.interval_index == 1);
    CHECK(host.physical_position().signed_units == 0);
    // The open is tested before its orders trade, and a breach closes there and then. The look
    // for a margin call comes behind the orders and finds nothing held.
    // Source: docs/pages/native-engine.md, "Risk limits".
    // expectation corrected: 1 -> 0 calls and receipts, 3 -> 2 orders and fills, 8 and 2 -> 10 units,
    // because the limit's close now comes before the call instead of behind it.
    CHECK(host.calls.empty());
    CHECK(events<no::MarginCallEvent>(host).empty());
    CHECK(events<no::AcceptedEvent>(host).size() == 2);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    REQUIRE(fills.size() == 2);
    CHECK(fills[0].interval_index() == 0 && fills[0].opened_units == 10
          && fills[0].resolved_price == 100);
    CHECK(fills[1].interval_index() == 1 && fills[1].closed_units == 10
          && fills[1].resolved_price == price);
    CHECK(fills[1].definition->origin == (sell_first ? Origin::Host : Origin::KernelRisk));
    CHECK((fills[1].ordinal < breaches[0].ordinal) == sell_first);
    return host.native_continuation_hash();
}

// At 90 equity is 393, 100 under the peak of 493 and 100 under the day's 493.
// One test reports one breach, the drawdown first.
auto both_limits() {
    Book host;
    auto s = setup();
    s.risk->max_intraday_loss = NativeLossLimit{100, false};
    s.risk->max_drawdown = NativeLossLimit{100, false};
    run(host, s, {100, 90});
    completed(host);
    const auto breaches = events<no::NativeRiskEvent>(host);
    REQUIRE(breaches.size() == 1);
    CHECK(breaches[0].kind == Kind::MaxDrawdown);
    CHECK(breaches[0].limit == 100 && breaches[0].observed == 100);
    CHECK(breaches[0].cursor.point.interval_index == 1);
    CHECK(host.native_risk_state().reason == Kind::MaxDrawdown);
    CHECK(host.physical_position().signed_units == 0);
    return host.native_continuation_hash();
}

// The host's sale of one trades at the opening and uses the last fill allowed.
// The close of the limit takes the nine that are left, so the look for a margin
// call finds nothing held. Source: docs/pages/native-engine.md: "each fill is a
// test", and "The program's orders that the same price has reached trade first,
// one after the other."
auto collected() {
    struct RankedSale : Book {
        void on_native_bar_open(const Bar&, const NativeDecisionContext& ctx) override {
            if (ctx.coordinate.interval_index != 1) return;
            auto sale = tx(-1, "first sale");
            sale.fill_priority.open = 1;
            put(*this, sale);
        }
    } host;
    auto s = setup();
    s.risk->max_fills_per_day = 2;
    run(host, s, {100, 90});
    completed(host);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    // expectation corrected: 4 -> 3 fills and orders, 1 -> 0 calls, the limit's close 1 -> 9 units,
    // because the limit is tested behind the host's sale and closes before the call has its turn.
    REQUIRE(fills.size() == 3);
    CHECK(fills[0].opened_units == 10);
    CHECK(fills[1].request().label == "first sale" && fills[1].closed_units == 1);
    CHECK(fills[1].cursor.point.path_phase == NativePathPhase::Open);
    CHECK(fills[2].definition->origin == Origin::KernelRisk);
    CHECK(fills[2].closed_units == 9 && fills[2].opened_units == 0 && fills[2].resolved_price == 90);
    CHECK(host.physical_position().signed_units == 0);
    const auto breaches = events<no::NativeRiskEvent>(host);
    REQUIRE(breaches.size() == 1);
    CHECK(breaches[0].kind == Kind::MaxFillsPerDay && breaches[0].limit == 2);
    // expectation corrected: 3 -> 2 observed and 4 -> 3 fills that day, for the same reason.
    CHECK(breaches[0].observed == 2 && host.native_risk_state().fills_today == 3);
    const auto accepted = events<no::AcceptedEvent>(host);
    REQUIRE(accepted.size() == 3);
    CHECK(accepted[2].handle() == fills[2].handle());
    CHECK(host.calls.empty() && events<no::MarginCallEvent>(host).empty());
    return host.native_continuation_hash();
}

template<class Run>
void replay(const char* name, Run run_once) {
    test(name, [&] {
        const auto first = run_once();
        CHECK(run_once() == first);
    });
}
} // namespace

int main() {
    replay("daily loss before collection", [] { return loss(Kind::MaxIntradayLoss, false); });
    replay("drawdown before collection", [] { return loss(Kind::MaxDrawdown, false); });
    replay("daily loss while flat", [] { return loss(Kind::MaxIntradayLoss, true); });
    replay("drawdown while flat", [] { return loss(Kind::MaxDrawdown, true); });
    replay("both limits at one test", both_limits);
    replay("fill limit ahead of the margin call", collected);
    return r4_test::failures ? 1 : 0;
}
