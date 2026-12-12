#include "entry_amount_fixture.hpp"

namespace {
using namespace entry_amount;
using pineforge::NativePathPhase;
using pineforge::NativePriceProvenance;

class Probe final : public Host {
public:
    Probe(Amount a, bool buy) : Host(a, false, 0, 100), buy(buy) {
        auto config = fixture_configuration();
        config.initial_capital = 1000;
        config.commission_type = static_cast<int>(pineforge::CommissionType::CASH_PER_CONTRACT);
        config.commission_value = 2.5;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_margin_call_enabled(true);
    }
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar != 0) return;
        if (amount == Amount::Fixed) {
            // The fixed buy of nine transacts ten ahead of the pending sell.
            strategy_entry("unit", false, missing, missing, 1);
            strategy_entry("opening", true, missing, missing, 9);
        } else {
            // Both limits are due at the same open. Each is sized on its own.
            constexpr double limit = 100;
            strategy_entry("opening", buy, limit, missing, amount == Amount::Cash ? 1000 : 100,
                           "", "", 0, type(amount));
            strategy_entry("unit", !buy, limit, missing, 1);
        }
        for (const auto& row : native_working_requests()) {
            const auto& d = *row.definition;
            if (d.request.label == "unit") peer = d.handle.incarnation;
            if (d.request.label == "opening") opening = d.handle.incarnation;
        }
    }
    void on_native_applied_event(const no::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext& context) override {
        Host::on_native_applied_event(e, context);
        const bool call = e.request().label == source::kMarginCallLabel;
        at_open &= e.cursor.point.path_phase == NativePathPhase::Open
            && e.cursor.point.provenance == (call ? NativePriceProvenance::CurrentExecution
                                                  : NativePriceProvenance::ModeledOHLCOpen);
    }
    const bool buy;
    bool at_open = true;
    std::uint64_t peer = 0, opening = 0;
};

bool check(Amount a, bool buy) {
    const bool fixed = a == Amount::Fixed;
    const char* label = fixed ? "fixed pair fills without a margin call"
        : buy ? "buy limit fills before the unit sell" : "unit buy fills before the sell limit";
    Probe p(a, buy);
    const bool done = p.completed({flat(0, 100), flat(1, 100), flat(2, 100)});
    const auto* opening = p.only_fill("opening");
    const auto* peer = p.only_fill("unit");
    // Require both handles and one fill per order before comparing their order and size.
    if (!done || !p.opening || !p.peer || !opening || !peer || p.fills.size() != 2) {
        const std::string reason = std::string(label)
            + ": completed " + std::to_string(done) + "/1, requests "
            + std::to_string((p.opening != 0) + (p.peer != 0)) + "/2, fills "
            + std::to_string(p.fills.size()) + "/2, unique opening "
            + std::to_string(opening != nullptr) + "/1, unique peer "
            + std::to_string(peer != nullptr) + "/1";
        return report("NOT COMPARED", reason.c_str(), a);
    }

    // Recorded on TradingView, read 2026-12-13: both limits fill at the
    // open, buy first, with no margin call. Cash leaves +9 when the buy
    // is for 10 and -9 when the sell is for 10. With 100 percent of the
    // equity the fills are the same, and the size leaves room for the fee.
    // Derived, not measured: the equity size 9.75. At a step of 0.25,
    // 1000 / (100 + 2.5) rounded down gives 39 steps, leaving +8.75 or
    // -8.75 after the one-unit trade (expectation corrected: 10 -> 9.75).
    const double units = a == Amount::Equity ? 9.75 : 10.0;
    const auto* first = buy ? opening : peer;
    const auto* second = buy ? peer : opening;
    const double position = buy ? units - 1 : 1 - units;
    const auto* call = p.only_fill(source::kMarginCallLabel);
    const bool ok = p.at_open && !call
        && opening->incarnation == p.opening && peer->incarnation == p.peer
        && opening->bar == 1 && opening->price == 100 && peer->bar == 1 && peer->price == 100
        && first->ordinal < second->ordinal
        && first->opened == (buy ? units : 1) && first->closed == 0
        && second->closed == 1 && second->opened == (buy ? 0 : position)
        && p.live_position_size() == position;
    return report(ok ? "PASS" : "FAIL", label, a);
}
} // namespace

int main() {
    bool ok = check(Amount::Fixed, true);
    for (bool buy : {false, true})
        for (auto a : {Amount::Cash, Amount::Equity}) ok &= check(a, buy);
    return ok ? 0 : 1;
}
