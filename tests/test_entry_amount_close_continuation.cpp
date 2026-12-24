#include "entry_amount_fixture.hpp"

namespace {
using namespace entry_amount;

class Probe final : public Host {
public:
    Probe(Amount a, int cap) : Host(a, true), cap(cap) {}
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        set_pine_risk_max_intraday_filled_orders(cap);
        if (last_bar == 0) strategy_entry("seed", true, missing, missing, 1);
        if (last_bar != 1) return;
        held = physical_position().signed_units;
        entry("opposite", false);
        pf_pending_order_v1_t row{};
        if (pending_order_count() == 1 && !pending_intent_view().copy_v1(0, &row)
            && std::string(row.id) == "opposite") {
            original = row.pine_frozen_market_instruction_transaction_units;
            quantity = row.qty;
        }
        strategy_close_all();
    }
    const int cap;
    double held = missing;
    double original = missing, quantity = missing;
};

bool check(Amount a) {
    Probe p(a, 3);
    const char* label = "opposite entry after counted close";
    const bool done = p.completed({flat(0, 80), flat(1, 80), flat(2, 80)});
    const auto* seed = p.only_fill("seed");
    const auto* close = p.only_fill("Close position order");
    const auto* next = p.only_fill("opposite");
    const bool measured = done && p.held == 1 && std::isfinite(p.original) && seed && seed->bar == 0
        && seed->opened == 1;
    // Derived, not measured: the turn closes the seed in the second fill
    // and opens 5 or 5.25 contracts from 825 or 850 at 160 per contract.
    const double contracts = a == Amount::Cash ? 5 : 5.25;
    // Rule 18: the turn's size is made at the call, so the view shows it for
    // every amount, the default equity one too: the seed's 1 plus the new
    // contracts, 1 + 5.25 = 6.25 (1 + 5 = 6 for cash), = p.original below.
    // expectation corrected: NaN -> 6.25 for the default equity call.
    const bool qty_matches = p.quantity == p.original;
    const std::array<const Fill*, 2> observed{seed, next};
    const auto matches = [&](const std::array<const Fill*, 2>& rows) {
        const auto& turn = *rows[1];
        return !close && rows[0]->at_close(ClosePoint::AfterCalculation)
            && turn.at_close(ClosePoint::AfterCalculation)
            && p.fills.size() == 2 && qty_matches && p.original == 1 + contracts
            && p.closed_trade_count() == 1
            && turn.ordinal > rows[0]->ordinal && turn.bar == 1
            && turn.price == 80 && turn.opened == -contracts && turn.closed == 1
            && p.live_position_size() == -contracts;
    };
    const bool matched = measured && next && matches(observed);
    bool ok = report(!measured ? "NOT COMPARED" : matched ? "PASS" : "FAIL", label, a);
    ok &= report(!matched ? "NOT COMPARED" : (rejects_wrong_close(observed, matches) ? "PASS" : "FAIL"),
                 "counted close rejects changed fill coordinates", a);
    // Derived from rule 22, not measured. The reversal is one fill even
    // though it closes and opens. A two-fill cap closes the new short at
    // the next open; the three-fill control above must leave it open.
    Probe limited(a, 2);
    const bool done_limited = limited.completed({flat(0, 80), flat(1, 80), flat(2, 81)});
    if (!matched || !done_limited || limited.held != 1) {
        std::fprintf(stderr, "NOT COMPARED %s: control %d/1 complete %d/1 held %g/1\n",
                     name(a), matched, done_limited, limited.held);
        return false;
    }
    const bool counted = limited.fills.size() == 3 && limited.fills[1].id == "opposite"
        && limited.fills[1].opened == -contracts && limited.fills[1].closed == 1
        && limited.fills.back().closed == contracts && limited.fills.back().bar == 2
        && limited.fills.back().price == 81 && limited.live_position_size() == 0
        && limited.trade_count() == 2
        && limited.get_trade(1).close_cause == pineforge::execution::CloseCause::FillCap;
    ok &= report(counted ? "PASS" : "FAIL", "two fills reach the daily cap", a);
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (auto a : {Amount::Cash, Amount::Equity, Amount::DefaultEquity}) ok &= check(a);
    return ok ? 0 : 1;
}
