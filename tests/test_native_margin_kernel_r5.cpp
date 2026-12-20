/*
 * R5 lane R5 — the two generic kernel additions the adapter's margin
 * re-lowering needed, and nothing else.
 *
 * ── 1. The broker's own liquidation ticket ─────────────────────────────
 *
 * The request origin and the closed trade's cause identify a liquidation
 * independently of any name the host supplies. 2.0.0 removed the host's
 * ticket names and its units answer, and with them the tests of naming the
 * ticket and of quantizing an answered quantity; the default ticket stays.
 */
#include "native_current_fixture.hpp"

#include <cmath>
#include <cstdio>
#include <optional>
#include <string>
#include <vector>

using namespace r4_test;

namespace {

Bar ohlc(int index, double open, double high, double low, double close) {
    return {open, high, low, close, 1.0, T + static_cast<int64_t>(index) * 60000};
}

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

// 20 units long at 100 on 1000 of capital at a 0.5 maintenance fraction; the
// second bar's low of 95 is the breach.
std::vector<Bar> tape() {
    return {ohlc(0, 100.0, 100.0, 100.0, 100.0), ohlc(1, 100.0, 101.0, 95.0, 96.0)};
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
    void on_margin_call(const no::MarginCallEvent& e) override { calls.push_back(e); }
};

std::vector<Trade> liquidation_rows(const Host& host) {
    std::vector<Trade> out;
    for (const auto& row : host.rows()) {
        if (row.close_cause == execution::CloseCause::Liquidation) out.push_back(row);
    }
    return out;
}

// Source: derived: rule :769. All fills of a call share its id.
// expectation corrected: position id -> call id,
// because a native trade carries the order's numbered id.
void default_ticket_is_the_kernels() {
    OpeningHost host;
    const auto s = ticket_spec("ticket-default");
    REQUIRE(host.configure_native(s).status == NativeSetupStatus::Applied);
    const auto bars = tape();
    host.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(host.last_error().empty());
    const auto rows = liquidation_rows(host);
    REQUIRE(rows.size() == 1);
    REQUIRE(!host.calls.empty());
    CHECK(rows[0].exit_id == host.calls[0].id);
    // Source: derived: rules :99, :768. A margin call's row has the exit comment `Margin call`.
    // expectation corrected: "" -> "Margin call", because the row keeps the call's comment.
    CHECK(rows[0].exit_comment == "Margin call");
}

void test(const char* name, void (*body)()) {
    scenario = name;
    try { body(); } catch (const Stop&) {}
}

} // namespace

int main() {
    test("default-ticket", default_ticket_is_the_kernels);
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
