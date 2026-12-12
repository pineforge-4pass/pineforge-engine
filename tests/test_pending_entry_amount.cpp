#include "entry_amount_fixture.hpp"

namespace {
using namespace entry_amount;

class Probe final : public Host {
public:
    using Host::Host;
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar != 0) return;
        entry("limit", true, 96);
        for (const auto& p : adapter_.fixture_pending_snapshots()) {
            if (p.staged || p.snapshot.source_id != "limit") continue;
            ++placements;
            remaining = p.snapshot.projection_remaining_qty;
        }
        if (pending_order_count() == 1 && pending_intent_view().copy_v1(0, &row) == 0
            && std::string(row.id) == "limit") ++mirrors;
    }
    int placements = 0, mirrors = 0;
    double remaining = missing;
    pf_pending_order_v1_t row{};
};

bool check(Amount a) {
    Probe p(a);
    // Typed and declared budgets use the resting limit. The declared default percent is sized at
    // placement on its limit, 850 / (96 * 2 * 1) = 4.427 floored to 4.25:
    // measured on TradingView with owned scripts (2026-12-05).
    // expectation corrected: 5.25 -> 4.25, because a resting limit is sized at
    // placement on its limit price, not on the fill bar's open.
    const bool complete = p.completed({flat(0, 120), flat(1, 80), flat(2, 80)});
    const auto* fill = p.only_fill("limit");
    const bool units = a == Amount::Fixed || a == Amount::UntypedUnits;
    // Both 825 cash and 850 of equity buy 4.25 on the quarter-unit grid at 96.
    const double contracts = units ? 5 : 4.25;
    const auto input_matches = [a](double q) {
        return a == Amount::DefaultEquity ? std::isnan(q) : q == operand(a);
    };
    const bool measured = complete && p.placements == 1 && p.mirrors == 1
        && p.row.market_admission_observation_command != 0
        && input_matches(p.row.qty) && p.row.qty_type == type(a)
        && input_matches(p.row.market_admission_observation_requested_quantity)
        && p.row.market_admission_observation_quantity_type == type(a)
        && fill && p.fills.size() == 1 && fill->incarnation == p.row.incarnation
        && fill->bar == 1 && fill->price == 80 && fill->opened == contracts && fill->closed == 0;
    const auto row = [&](const char* label, bool ok) {
        return report(!measured ? "NOT COMPARED" : (ok ? "PASS" : "FAIL"), label, a);
    };
    const double fixed = p.row.market_admission_observation_quantized_fixed_quantity;
    bool ok = row("admission fixed quantity", units ? fixed == 5 : std::isnan(fixed));
    ok &= row("remaining contracts before fill", p.remaining == contracts);
    ok &= row("unit intent before fill", p.row.quantity_intent_kind == 2U
              && p.row.quantity_intent_units == contracts
              && p.row.quantity_intent_numerator == 0 && p.row.quantity_intent_denominator == 0);
    return ok;
}

bool stop_keeps_call_units_across_gap(Amount amount, double budget, double expected) {
    class StopProbe final : public Host {
    public:
        StopProbe(Amount a, double value) : Host(a), budget_(value) {}
        void on_source_bar(const Bar&) override {
            last_bar = pine_bar_index();
            if (last_bar != 0) return;
            before = physical_position().signed_units;
            strategy_entry("stop", true, missing, 100, budget_, "", "", 0, type(this->amount));
        }
        const double budget_;
        double before = missing;
    } p(amount, budget);
    const bool complete = p.completed({flat(0, 90), flat(1, 125), flat(2, 125)});
    const auto* fill = p.only_fill("stop");
    const char* label = "stop across an opening gap";
    if (!complete || p.before != 0 || p.fills.size() != 1 || !fill
        || fill->bar != 1 || fill->price != 125 || fill->closed != 0) {
        std::fprintf(stderr, "NOT COMPARED %s / %s: complete=%d/1 before=%g/0 fills=%zu/1 "
                            "bar=%d/1 price=%g/125 closed=%g/0\n",
                     label, name(amount), complete, p.before, p.fills.size(),
                     fill ? fill->bar : -1, fill ? fill->price : missing, fill ? fill->closed : missing);
        return false;
    }
    const bool ok = fill->opened == expected && p.live_position_size() == expected;
    if (!ok) std::fprintf(stderr, "FAIL %s / %s: opened=%g position=%g expected=%g\n",
                          label, name(amount), fill->opened, p.live_position_size(), expected);
    return ok;
}
} // namespace

int main() {
    // 3.9999999% of 20,000 buys just under four contracts at 100
    // (point value 2). Floor to 3.75 now; sizing at 125 would buy 3.
    bool ok = stop_keeps_call_units_across_gap(Amount::Equity, 3.9999999, 3.75);
    // Measured on TradingView (2026-12-12): a cash buy keeps the quantity set at its stop level through a gap.
    // 949.99998 / (100 * 2) floors to 4.5, not 3.75 at the open.
    ok &= stop_keeps_call_units_across_gap(Amount::Cash, 949.99998, 4.5);
    for (auto a : {Amount::Cash, Amount::Equity, Amount::DefaultEquity,
                   Amount::Fixed, Amount::UntypedUnits}) ok &= check(a);
    return ok ? 0 : 1;
}
