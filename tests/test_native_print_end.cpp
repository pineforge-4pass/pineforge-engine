#include "native_current_fixture.hpp"

#include <iostream>
#include <string>

namespace {
using namespace r4_test;

struct Book final : Host {
    no::RequestHandle resting;
    std::string trace;
    int prints = 0;
    double units = 0;
    double price = 0;
    int bar = -1;

    void on_native_print_end(const NativeDecisionContext& context) override {
        trace += '|';
        if (++prints != 1) return;
        units = physical_position().signed_units;
        bar = context.coordinate.interval_index;
        const auto point = current_execution_point();
        REQUIRE(point);
        price = point->price;
        CHECK(point->decision.coordinate.ordinal == context.coordinate.ordinal);
        CHECK(cancel(resting).status == no::CancelStatus::Cancelled);
        apply(*this, put(*this, flat("C")));
    }
};

void check() {
    Book book;
    book.calculation = [&](Host& host) {
        if (host.calculations != 1) return;
        for (const char* id : {"A", "B"}) {
            auto order = tx(2, id);
            order.trigger = no::Stop{53};
            put(host, order);
        }
        auto later = tx(2, "later");
        later.trigger = no::Stop{55};
        book.resting = put(host, later);
    };
    book.notification = [&](Host&, const no::ExecutionAppliedEvent& fill) {
        book.trace += fill.request().label;
    };
    const Bar bars[] = {{50, 51, 49, 50, 1, T},
                        {50, 56, 49, 54, 1, T + 60'000},
                        {54, 58, 52, 54, 1, T + 120'000}};
    REQUIRE(book.configure_native(spec("print-end")).status == NativeSetupStatus::Applied);
    book.run(bars, 3);
    if (!book.last_error().empty() || book.native_state().kind != NativeLifecycleKind::Completed
        || book.calculations != 3) {
        std::cerr << "NOT COMPARED: expected completion in 3 bars, got "
                  << book.calculations << " calculations, error '" << book.last_error() << "'\n";
        ++failures;
        return;
    }
    // Both stops are heard at 53, then the print ends, then its hook's close
    // is heard, with no second print end. native_host.hpp, on_native_print_end:
    // "Once after the fills at a print and their applied hooks, before the
    // next price." expectation corrected: |ABC -> AB|C, because the applied
    // hooks no longer wait for the high at 56.
    if (book.trace != "AB|C" || book.prints != 1 || book.bar != 1 || book.price != 53
        || book.units != 4 || book.physical_position().signed_units != 0) {
        std::cerr << "FAIL expected AB|C, prints 1, bar 1, price 53, units 4 then 0; got "
                  << book.trace << ", prints " << book.prints << ", bar " << book.bar
                  << ", price " << book.price << ", units " << book.units
                  << " then " << book.physical_position().signed_units << '\n';
        ++failures;
    }
}
} // namespace

int main() {
    r4_test::test("fills at a shared price", check);
    return r4_test::failures ? 1 : 0;
}
