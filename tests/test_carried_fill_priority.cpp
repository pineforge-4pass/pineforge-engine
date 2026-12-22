#include "native_current_fixture.hpp"

#include <exception>
#include <iostream>

namespace {
using namespace r4_test;
using Priority = no::Request::FillPointPriority;

// Derived, not measured. docs/order-machine.md:139,464-471,540-545,553;
// include/pineforge/native_order.hpp:582-592: explicit equal ranks give
// both sides the same priority. The unused field would put the buy first.
// At the close (32) or the next open (35), the older sale opens -2.
// The buy closes 2 of its 3 units and opens +1, all at that same point.
bool tied(bool next) {
    const char* name = next ? "carried open" : "sending close";
    auto sale = tx(-2, "sale");
    auto buy = tx(3, "buy");
    sale.fill_priority = next ? Priority{6, 9} : Priority{9, 6};
    buy.fill_priority = next ? Priority{6, 2} : Priority{2, 6};

    Host host;
    int accepted = 0;
    host.calculation = [&](Host& h) {
        if (h.calculations != 1) return;
        for (const auto* request : {&sale, &buy}) {
            const auto result = h.submit(*request);
            if (result.status == no::SubmitStatus::Accepted && result.handle) ++accepted;
        }
    };
    auto setup = spec("tied-ranks");
    setup.initial_capital = 900;
    setup.price_tick = 0.5;
    setup.close_execution = next ? NativeCloseExecution::NextEligiblePoint
                                 : NativeCloseExecution::AfterCalculation;
    const auto status = host.configure_native(setup).status;
    if (status != NativeSetupStatus::Applied) {
        std::cerr << "NOT COMPARED " << name << ": setup=" << static_cast<int>(status)
                  << '/' << static_cast<int>(NativeSetupStatus::Applied) << '\n';
        return false;
    }
    const Bar bars[] = {{32, 32, 32, 32, 1, T}, {35, 35, 35, 35, 1, T + 60'000}};
    host.run(bars, 2);
    const auto fills = events<no::ExecutionAppliedEvent>(host);
    const bool complete = host.native_state().kind == NativeLifecycleKind::Completed;
    if (!complete || !host.last_error().empty() || host.calculations != 2 || accepted != 2
        || fills.size() != 2) {
        std::cerr << "NOT COMPARED " << name << ": completed=" << complete << "/1 error='"
                  << host.last_error() << "'/'' calculations=" << host.calculations
                  << "/2 accepted=" << accepted << "/2 fills=" << fills.size() << "/2\n";
        return false;
    }
    const auto& first = fills[0];
    const auto& second = fills[1];
    const auto at = next ? NativePathPhase::Open : NativePathPhase::Close;
    const double price = next ? 35 : 32;
    const auto matches = [&](const no::ExecutionAppliedEvent& fill, const no::Request& sent) {
        const auto& request = fill.request();
        return fill.interval_index() == (next ? 1 : 0) && fill.cursor.point.path_phase == at
            && fill.resolved_price == price && request.label == sent.label
            && request.fill_priority.open == sent.fill_priority.open
            && request.fill_priority.path == sent.fill_priority.path;
    };
    if (!matches(first, sale) || !matches(second, buy) || first.ordinal >= second.ordinal
        || first.cursor.point.ordinal != second.cursor.point.ordinal || first.opened_units != -2
        || second.closed_units != 2 || second.opened_units != 1 || host.physical_position().signed_units != 1) {
        std::cerr << "FAIL " << name << ": order=" << first.request().label << ',' << second.request().label
                  << "/sale,buy prices=" << first.resolved_price << ',' << second.resolved_price
                  << '/' << price << ',' << price << " opened=" << first.opened_units << "/-2 then "
                  << second.opened_units << "/1 closed=" << second.closed_units << "/2\n";
        return false;
    }
    return true;
}
} // namespace

int main() try {
    bool ok = tied(false);
    ok &= tied(true);
    return ok ? 0 : 1;
} catch (const std::exception& e) {
    std::cerr << "NOT COMPARED priority: " << e.what() << '\n';
    return 1;
}
