// SPDX-License-Identifier: Apache-2.0
#include "native_current_fixture.hpp"

#include <initializer_list>
#include <iostream>
#include <sstream>

namespace {
using namespace r4_test;

struct PrintHost final : Host {
    mutable std::ostringstream trace;

    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        trace << "terms " << facts.definition->request.label << ':' << facts.position.signed_units << ' ';
        return Host::resolve_execution_terms(facts);
    }

    void on_native_applied(const no::ExecutionAppliedEvent& fill, const NativeDecisionContext&) override {
        trace << "applied " << fill.request().label << ':' << physical_position().signed_units << ' ';
    }

    void on_native_print_end(const NativeDecisionContext&) override {
        trace << "end:" << physical_position().signed_units;
    }
};

void check_print(std::initializer_list<const char*> labels, const char* expected) {
    PrintHost book;
    auto setup = spec("applied-order");
    setup.close_execution = NativeCloseExecution::NextEligiblePoint;
    const Bar warmup{50, 50, 50, 50, 1, T - 60'000};
    const bool ready = book.configure_native(setup).status == NativeSetupStatus::Applied
        && book.stream_begin(&warmup, 1, "1", "1") && book.stream_push_tick({T, 1, 50, 1});
    std::size_t accepted = 0;
    if (ready) {
        for (const char* label : labels)
            if (book.submit(tx(1, label)).status == no::SubmitStatus::Accepted) ++accepted;
    }
    if (accepted != labels.size() || !book.stream_push_tick({T + 1, 2, 53, 1}) || !book.stream_end(false)) {
        std::cerr << "NOT COMPARED: expected completed stream with " << labels.size()
                  << " orders, got ready=" << ready << ", accepted=" << accepted
                  << ", error='" << book.last_error() << "'\n";
        ++failures;
        return;
    }

    const auto fills = events<no::ExecutionAppliedEvent>(book);
    std::size_t at_print = 0;
    for (const auto& fill : fills) {
        if (fill.cursor.point.provenance == NativePriceProvenance::ObservedPrint
            && fill.effective_time_ms() == T + 1 && fill.resolved_price == 53) ++at_print;
    }
    if (fills.size() != labels.size() || at_print != labels.size()) {
        std::cerr << "NOT COMPARED: expected " << labels.size() << " fills at 53 on the second print, got "
                  << at_print << " there out of " << fills.size() << " total\n";
        ++failures;
        return;
    }
    if (book.trace.str() != expected) {
        std::cerr << "FAIL expected " << expected << "; got " << book.trace.str() << '\n';
        ++failures;
    }
}
} // namespace

int main() {
    // expectation corrected: every order traded, then the hooks -> each hook behind its own fill,
    // because "The program hears of each fill in `on_native_applied` before the next order is
    // taken" (docs/pages/native-engine.md, "Native requests"), as in 1.16.0. So the first hook
    // reads one unit, 2 -> 1 and 3 -> 1, and the second of three reads two, 3 -> 2.
    r4_test::test("two orders at one print", [] {
        check_print({"A", "B"}, "terms A:0 applied A:1 terms B:1 applied B:2 end:2");
    });
    r4_test::test("three orders at one print", [] {
        check_print({"A", "B", "C"}, "terms A:0 applied A:1 terms B:1 applied B:2 terms C:2 applied C:3 end:3");
    });
    return r4_test::failures ? 1 : 0;
}
