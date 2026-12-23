/*
 * What a margin call of a native run is called: the label and the comment of its order, and
 * with them the exit id and the exit comment of the trades it closes. A program can name both
 * itself. The request's origin and the trade's cause tell a margin call without its name.
 */
#include "native_current_fixture.hpp"

#include <cstdio>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

NativeRunSpec ticket_spec(const char* key) {
    NativeRunSpec s;
    // Reads its whole event record once the run has ended (V19-B).
    s.event_retention = NativeEventRetention::Full;
    s.identity = {key, 1};
    s.input_tf = "1";
    s.script_tf = "1";
    s.tickerid = "TEST:MARGIN";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 1000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = 0.01;
    s.fee_kind = NativeFeeKind::CashPerExecution;
    s.fee_value = 0.0;
    s.close_execution = NativeCloseExecution::AfterCalculation;
    NativeMarginModel m;
    m.initial_long = 0.5;
    m.initial_short = 0.5;
    m.maintenance_long = 0.5;
    m.maintenance_short = 0.5;
    s.margin = m;
    return s;
}

struct OpeningHost final : Host {
    int bars = 0;
    std::vector<no::MarginCallEvent> calls;
    OpeningHost() {
        calculation = [](Host& self) {
            auto& host = static_cast<OpeningHost&>(self);
            if (host.bars++ == 0) (void)put(host, tx(20.0, "entry"));
        };
    }
    void on_native_margin_call(const no::MarginCallEvent& e) override { calls.push_back(e); }
};

std::vector<Trade> liquidation_rows(const Host& host) {
    std::vector<Trade> out;
    for (const auto& row : host.rows()) {
        if (row.close_cause == execution::CloseCause::Liquidation) out.push_back(row);
    }
    return out;
}

// 20 units from 100 on a capital of 1000, at half margin. At 95 the money is 900 against 950
// and at 90 805 against 853: two calls sell a part. At 40 no money is left, and the third
// sells the rest.
// Source: docs/pages/native-engine.md: "That is the label of its order and the exit id of every
// trade it closes, and `Margin call` is the exit comment. A program can put its own words there".
// expectation corrected: "__kernel_liquidation__" and "Margin liquidation" -> "Margin call <n>" and
// "Margin call" for a call without a name, because the run numbers its calls.
void a_program_names_its_calls() {
    struct Names { const char *label, *comment; };
    constexpr Names names[] = {{"", ""}, {"forced sale", ""}, {"", "too little money"},
                               {"forced sale", "too little money"}};
    for (const auto& [label, comment] : names) {
        OpeningHost host;
        auto s = ticket_spec("call-names");
        s.margin->liquidation_label = label;
        s.margin->liquidation_comment = comment;
        run(host, s, {100, 100, 95, 90, 40});
        completed(host);
        CHECK(host.lots().empty());
        std::vector<no::AcceptedEvent> orders;
        for (const auto& event : events<no::AcceptedEvent>(host))
            if (event.definition->origin == no::RequestOrigin::KernelLiquidation) orders.push_back(event);
        const auto rows = liquidation_rows(host);
        REQUIRE(host.calls.size() == 3 && orders.size() == 3 && rows.size() == 3);
        for (std::size_t i = 0; i < 3; ++i) {
            const std::string number = "Margin call " + std::to_string(i);
            const std::string id = *label ? label : number;
            const std::string note = *comment ? comment : "Margin call";
            CHECK(orders[i].request().label == id && rows[i].exit_id == id);
            CHECK(orders[i].request().comment == note && rows[i].exit_comment == note);
            // The notice still says which call it is.
            CHECK(host.calls[i].id == number);
        }
    }
}

// Source: docs/pages/native-engine.md: "The two names fold into the spec digest only when one of
// them is set."
void a_name_moves_the_digest() {
    const auto plain = ticket_spec("call-names");
    auto label = plain, comment = plain;
    label.margin->liquidation_label = comment.margin->liquidation_comment = "forced sale";
    CHECK(native_run_spec_digest(label) != native_run_spec_digest(plain));
    CHECK(native_run_spec_digest(comment) != native_run_spec_digest(plain));
    CHECK(native_run_spec_digest(label) != native_run_spec_digest(comment));
}

void test(const char* name, void (*body)()) {
    scenario = name;
    try { body(); } catch (const Stop&) {}
}

} // namespace

int main() {
    test("call-names", a_program_names_its_calls);
    test("names-digest", a_name_moves_the_digest);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
