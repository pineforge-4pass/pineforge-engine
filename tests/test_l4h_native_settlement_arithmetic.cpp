// A32 native witnesses for the generic settlement ticket handoff and exact
// selected-opening reduction arithmetic. No source adapter participates.
#include "native_current_fixture.hpp"

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

using namespace r4_test;

namespace {

std::uint64_t bits(double value) {
    std::uint64_t result = 0;
    static_assert(sizeof(result) == sizeof(value), "binary64 width");
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

constexpr double kCashPerOrder = 5.1494;
// Derived from rule 17; the old value had no TradingView reading
constexpr double kInspectedTicket = kCashPerOrder;
constexpr double kRecomputedTicket = 5.1494000000000018;
constexpr std::array<double, 3> kTicketOpeningUnits{0.0001, 0.0001, 0.001};
// expectation corrected: 0.0012000000000000001 -> 0.0012, the sum of the three doubles -> the
// size of the 120,000 units they hold, because a size "reads as the `double` next to its
// decimal" (docs/pages/native-engine.md, "How the account reckons").
constexpr double kTicketClosedUnits = 0.0012;

class TicketHost final : public Host {
public:
    mutable bool saw_close_precommit = false;
    mutable double precommit_inspected_ticket = 0.0;
    mutable double precommit_preview_ticket = 0.0;

    NativePrecommitVerdict validate_execution_precommit(
            const NativePrecommitView& view) const override {
        if (view.definition && view.definition->request.label == "ticket-close") {
            saw_close_precommit = true;
            precommit_inspected_ticket = view.inspected_current_ticket;
            precommit_preview_ticket = view.account.current_ticket;
        }
        return NativePrecommitVerdict::Proceed;
    }
};

void inspected_ticket_is_installed_bitwise() {
    TicketHost host;
    NativeCurrentExecutionPreview preview;
    NativeCurrentExecutionResult executed = NativeCurrentRefusal::NoExecutionContext;
    host.calculation = [&](Host& base) {
        if (base.calculations != 1) return;
        std::vector<no::RequestHandle> openings;
        for (const double units : kTicketOpeningUnits) {
            const auto opening = put(base, tx(units, "ticket-opening"));
            apply(base, opening);
            openings.push_back(opening);
        }
        auto close = flat("ticket-close");
        close.owner = no::BindOpenings{openings, base.cycle()};
        const auto handle = put(base, close);
        preview = base.inspect_current_execution(command(handle));
        executed = base.execute_current(command(handle));
    };

    run(host, spec("l4h-ticket", kCashPerOrder), {100.0});

    CHECK(bits(kInspectedTicket) != bits(kRecomputedTicket));
    CHECK(!preview.refusal);
    CHECK(preview.settlement_readiness == ex::Status::Applied);
    CHECK(bits(preview.account.current_ticket) == bits(kInspectedTicket));
    CHECK(host.saw_close_precommit);
    CHECK(bits(host.precommit_inspected_ticket) == bits(kInspectedTicket));
    CHECK(bits(host.precommit_preview_ticket) == bits(kInspectedTicket));
    CHECK(std::holds_alternative<no::ExecutionAppliedEvent>(executed));
    if (const auto* event = std::get_if<no::ExecutionAppliedEvent>(&executed)) {
        CHECK(bits(event->current_ticket) == bits(kInspectedTicket));
        CHECK(bits(event->current_ticket) == bits(preview.account.current_ticket));
        CHECK(event->closed_units == kTicketClosedUnits);
        CHECK(event->closed_trade_count == 3);
    }
    CHECK(host.physical_position().signed_units == 0.0);
    completed(host);
}

constexpr double kDustOpening = 0x1p-48;
constexpr double kOpeningA = 0x1.f5905cf7f98a2p+4;
constexpr double kOpeningB = 0x1.f5905cf7f98a1p+4;
// derived from rule 18 and the 1e-8 unit
// expectation corrected: a count times 1e-8 -> the count divided by 1e8, for the reason given
// at kTicketClosedUnits.
constexpr double kBookedLot = 31.34774491;
constexpr double kSelectedExposure = 62.69548982;

void stop_reduction_consumes_exact_selected_openings() {
    Host host;
    no::RequestHandle stop;
    host.calculation = [&](Host& base) {
        if (base.calculations != 1) return;
        std::vector<no::RequestHandle> openings;
        // derived from rule 18 and the 1e-8 unit
        const auto dust = base.submit(tx(kDustOpening, "below-one-unit"));
        CHECK(dust.status == no::SubmitStatus::Rejected && !dust.handle);
        CHECK(dust.reason == no::RequestRejectReason::InvalidQuantity);
        for (const double units : {kOpeningA, kOpeningB}) {
            const auto opening = put(base, tx(units, "selected-opening"));
            CHECK(apply(base, opening).opened_units == kBookedLot);
            openings.push_back(opening);
        }
        CHECK(base.physical_position().signed_units == kSelectedExposure);
        auto reduction = reduce((kDustOpening + kOpeningA) + kOpeningB, "selected-stop");
        reduction.owner = no::BindOpenings{openings, base.cycle()};
        reduction.trigger = no::Stop{99.0};
        stop = put(base, reduction);
    };

    REQUIRE(host.configure_native(spec("l4h-selected-stop")).status
            == NativeSetupStatus::Applied);
    const std::array<Bar, 2> bars{{
        {100.0, 100.0, 100.0, 100.0, 1.0, T},
        {100.0, 100.0, 98.0, 98.0, 1.0, T + 60000},
    }};
    host.run(bars.data(), static_cast<int>(bars.size()));

    // derived from rule 18 and the 1e-8 unit
    CHECK(host.physical_position().signed_units == 0.0);
    CHECK(host.rows().size() == 2);
    const auto applied = events<no::ExecutionAppliedEvent>(host);
    const auto found = std::find_if(applied.begin(), applied.end(),
        [&](const no::ExecutionAppliedEvent& event) { return event.handle() == stop; });
    CHECK(found != applied.end());
    if (found != applied.end()) {
        CHECK(found->closed_units == kSelectedExposure);
        // derived from rule 18 and the 1e-8 unit
        CHECK(found->closed_trade_count == 2);
        CHECK(found->terminal);
    }
    completed(host);
}

} // namespace

int main() {
    test("inspected ticket is installed bitwise", inspected_ticket_is_installed_bitwise);
    test("Stop consumes selected openings after a sub-unit refusal",
         stop_reduction_consumes_exact_selected_openings);
    std::printf("L4h native settlement arithmetic: %d checks, %d failures\n",
                checks, failures);
    return failures == 0 ? 0 : 1;
}
