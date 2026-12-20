#include "native_terms_fixture.hpp"

using namespace r4_test;
using namespace r4_terms;

int main() {
    test("a large imported lot without a declared step", [] {
        TermsHost host;
        host.resolver = [](const NativeExecutionTermsFacts& facts) {
            no::ExecutionTerms terms{facts.default_resolved_price, std::nullopt};
            if (std::holds_alternative<no::HostSized>(facts.definition->request.intent)) {
                terms.units = 2.005;
                terms.grid_policy = no::ExecutionGridPolicy::ExplicitUnits;
            }
            return terms;
        };
        host.calculation = [](Host& h) {
            h.seed(1e16, 100.0, 41);
            // A cut between counts must leave the full lot available.
            const auto cut = h.submit(reduce(2.005));
            CHECK(cut.status == no::SubmitStatus::Rejected);
            CHECK(cut.reason == no::RequestRejectReason::OffGrid);
            const auto deferred = h.execute_current(command(put(h, host_close())));
            const auto* refusal = std::get_if<no::MatchRejectedEvent>(&deferred);
            REQUIRE(refusal);
            CHECK(refusal->reason == no::MatchRejectReason::UnrepresentableQuantity);
            const auto filled = apply(h, put(h, flat()));
            CHECK(filled.closed_units == 1e16);
            CHECK(h.lots().empty());
        };
        run(host, spec("large-lot"), {100});
        completed(host);
        REQUIRE(host.rows().size() == 1);
        CHECK(host.rows()[host.rows().base()].qty == 1e16);
    });
    test("a margin sale can spend more counts than a double can distinguish", [] {
        Host host;
        host.calculation = [](Host& h) {
            if (h.calculations == 1) h.seed(1e16, 100.0, 42);
        };
        auto setup = spec("large-lot-margin");
        setup.quantity_grid = 0.1;
        setup.margin = NativeMarginModel{0, 1, 0.5, std::nullopt, 4};
        run(host, setup, {100, 100});
        completed(host);
        const auto calls = events<no::MarginCallReceipt>(host);
        REQUIRE(calls.size() == 1);
        CHECK(calls.front().call.required == 5e17);
        CHECK(calls.front().call.units == 1e16);
        CHECK(host.lots().empty());
    });
    for (const bool declared : {false, true}) {
        test(declared ? "two large lots, declared step" : "two large lots, no declared step", [declared] {
            Host host;
            host.calculation = [](Host& h) {
                if (h.calculations > 1) return;
                for (int i = 0; i < 2; ++i) apply(h, put(h, tx(50000000)));
                CHECK(h.physical_position().signed_units == 100000000);
                CHECK(apply(h, put(h, reduce(60000000))).closed_units == 60000000);
            };
            auto setup = spec("two-large-lots");
            setup.initial_capital = 1e11;
            if (declared) setup.quantity_grid = 1e-8;
            run(host, setup, {100, 100});
            completed(host);
            CHECK(host.physical_position().signed_units == 40000000);
            REQUIRE(host.lots().size() == 1);
            CHECK(host.lots().front().qty == 40000000);
        });
    }
    test("a position cap above every count never binds", [] {
        Host host;
        host.calculation = [](Host& h) { apply(h, put(h, tx(1))); };
        auto setup = spec("large-cap");
        setup.max_abs_units = 1e12;
        run(host, setup, {100});
        completed(host);
        REQUIRE(host.lots().size() == 1);
        CHECK(host.lots().front().qty == 1);
    });
    return failures ? 1 : 0;
}
