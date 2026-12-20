// SPDX-License-Identifier: Apache-2.0
// A native host that records its own failure while an order trades, then
// throws a non-standard exception from the fill notice: the run fails with
// the recorded text and code. An empty text stays empty, as
// docs/pages/run-failure-codes.md says.
#include "native_current_fixture.hpp"

#include <pineforge/run_failure.hpp>

#include <string>

namespace {
using namespace r4_test;

void recorded_text_kept(const char* text) {
    Host host;
    host.calculation = [](Host& h) {
        if (h.calculations == 1) put(h, tx(1, "buy"));
    };
    host.notification = [text](Host& h, const no::ExecutionAppliedEvent&) {
        note_run_failure(h, text, RunFailureCode::strategy_runtime_error);
        throw 42;
    };
    run(host, spec("empty-failure-text"), {100, 100, 100});
    CHECK(!host.notified.empty());
    if (host.last_error() != text)
        std::printf(" text=\"%s\" wanted=\"%s\"\n", host.last_error().c_str(), text);
    CHECK(host.last_error() == text);
    CHECK(run_failure_value_of(host).code == RunFailureCode::strategy_runtime_error);
}
} // namespace

int main() {
    test("recorded text is kept", [] { recorded_text_kept("host stop"); });
    test("recorded empty text is kept", [] { recorded_text_kept(""); });
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures != 0;
}
