// SPDX-License-Identifier: Apache-2.0
// "A reduction is never an opening, so exits, brackets and the margin model's
// own liquidation still fill." (docs/pages/native-engine.md, "The block")
//
// The account starts with 1600 and holds five units from 100. At ten against
// them the loss is 5 * 10 = 50, which is the drawdown limit: openings are
// blocked from there on. The order is sent at that price and meets the next
// one, 100. With the five units still held the equity is 1600 again by then,
// so a share f of it comes to 1600 * f / 100 = 16 * f units. A host that sizes
// the order itself answers the same number.
#include "native_current_fixture.hpp"

#include <optional>
#include <string>

using namespace r4_test;

namespace {

struct Row {
    const char* name;
    bool held;     // the five units, or nothing
    bool against;  // against the five units, or on their side
    double share;  // of the equity, taken at the fill
    double left;   // units held at the end
    bool trades;
};

const Row rows[] = {
    {"closes a part", true, true, 0.125, 3, true},   // 16 * 1/8 = 2, and 5 - 2 = 3
    {"closes all", true, true, 0.3125, 0, true},     // 16 * 5/16 = 5, and 5 - 5 = 0
    {"would turn", true, true, 0.5, 5, false},       // 16 * 1/2 = 8 would open 8 - 5 = 3
    {"would add", true, false, 0.125, 5, false},     // 16 * 1/8 = 2 would all open
    // Closed at the loss of 50: 1550 * 1/8 / 100 = 1.9375, or the host's 2, would all open.
    {"nothing held, one side", false, true, 0.125, 0, false},
    {"nothing held, other side", false, false, 0.125, 0, false},
};

struct Way {
    double side;    // 1: the five units are long, -1: short
    bool by_host;   // sized by the host, or as a share of the equity
    bool priced;    // a limit, or a market order
    bool replaces;  // takes the place of a waiting order
};

struct Sizer final : Host {
    double units = 0;
    no::ExecutionTerms resolve_execution_terms(
            const NativeExecutionTermsFacts& facts) const override {
        no::ExecutionTerms terms{facts.default_resolved_price, std::nullopt,
                                 no::OpeningShape::Transact};
        const auto& intent = facts.definition->request.intent;
        if (std::holds_alternative<no::HostSized>(intent)) terms.units = units;
        return terms;
    }
};

// Plays one row and returns why the call refused the order, if it did.
std::optional<no::RequestRejectReason> play(Sizer& host, const Row& row, const Way& way) {
    const bool buys = (way.side > 0) != row.against;
    const auto side = buys ? no::Side::Long : no::Side::Short;
    no::Request order{no::Sized{side, no::EquityFraction{row.share}, no::SizeTime::AtMatch},
                      "sized", ""};
    if (way.by_host) order.intent = no::HostSized{no::HostSizedKind::Open, side};
    if (way.priced) order.trigger = no::Limit{100};
    // The order it replaces waits at a price that is never reached.
    no::Request waiting = order;
    waiting.trigger = no::Limit{buys ? 50.0 : 200.0};

    no::RequestHandle working;
    std::optional<no::RequestRejectReason> refused;
    host.units = 16 * row.share;
    host.calculation = [&](Host& h) {
        if (h.calculations == 1) put(h, tx(5 * way.side, "enter"));
        if (h.calculations == 2 && way.replaces) working = put(h, waiting);
        if (h.calculations == 2 && !row.held) put(h, flat("out"));
        if (h.calculations != 3) return;
        CHECK(h.native_risk_state().blocked);
        near(h.physical_position().signed_units, row.held ? 5 * way.side : 0);
        refused = way.replaces ? h.replace(working, order).reason : h.submit(order).reason;
    };
    auto setup = spec("block keeps closes");
    setup.initial_capital = 1600;
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    setup.risk.emplace().max_drawdown = NativeLossLimit{50, false};
    run(host, setup, {100, 100, 100 - 10 * way.side, 100});
    completed(host);
    return refused;
}

void what_is_held(const Row& row, const Way& way) {
    Sizer host;
    (void)play(host, row, way);
    int fills = 0;
    for (const auto& fill : events<no::ExecutionAppliedEvent>(host))
        if (fill.request().label == "sized") ++fills;
    CHECK(fills == (row.trades ? 1 : 0));
    near(host.physical_position().signed_units, row.left * way.side);
}

// Against the position the size decides whether the order opens, so its fill
// refuses it. Any other order here can only open, so its call does.
void where_it_is_refused(const Row& row, const Way& way) {
    Sizer host;
    const auto refused = play(host, row, way);
    const auto denied = events<no::MatchRejectedEvent>(host);
    if (!row.held || !row.against) {
        CHECK(refused == no::RequestRejectReason::PlacementAdmission);
        CHECK(denied.empty());
        return;
    }
    CHECK(!refused);
    REQUIRE(denied.size() == 1);
    CHECK(denied[0].reason == no::MatchRejectReason::RiskLimit);
    CHECK(denied[0].cursor.point.interval_index == 3);
}

void every_way(const Row& row) {
    for (const double side : {1.0, -1.0})
        for (const bool by_host : {false, true})
            for (const bool priced : {false, true})
                for (const bool replaces : {false, true}) {
                    const Way way{side, by_host, priced, replaces};
                    std::string name = row.name;
                    name += side > 0 ? ", long" : ", short";
                    name += by_host ? ", by the host" : ", by equity";
                    name += priced ? ", limit" : ", market";
                    name += replaces ? ", replaced" : ", sent";
                    test(name.c_str(), [&] { what_is_held(row, way); });
                    if (row.trades) continue;
                    name = "refusal: " + name;
                    test(name.c_str(), [&] { where_it_is_refused(row, way); });
                }
}

}  // namespace

int main() {
    for (const Row& row : rows) every_way(row);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
