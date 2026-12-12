#include "entry_amount_fixture.hpp"

namespace {
using namespace entry_amount;

class Probe final : public Host {
public:
    Probe(Amount a, bool all) : Host(a), all(all) {}
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("seed", true, missing, missing, 1);
        if (last_bar != 1) return;
        entry("next", false);
        for (const auto& p : adapter_.fixture_pending_snapshots())
            if (!p.staged && p.snapshot.source_id == "next") original = p.incarnation;
        if (all) strategy_close_all();
        else strategy_close("");
        for (const auto& p : adapter_.fixture_pending_snapshots()) {
            if (p.staged && p.snapshot.source_id == "next")
                parent = p.snapshot.paired_reversal_parent.incarnation;
        }
    }
    const bool all;
    std::uint64_t original = 0, parent = 0;
};

bool check(Amount a, bool all) {
    Probe p(a, all);
    const bool done = p.completed({flat(0, 80), bar(1, 80, 120, 80, 120),
                                   flat(2, 80), flat(3, 80)});
    const char* label = all ? "close_all" : "empty close";
    const auto* seed = p.only_fill("seed");
    const auto* close = p.only_fill(all ? "__close__" : "__pine_close_all");
    // Check the seed and the original order handle before comparing fills.
    if (!done || !p.original || !seed || seed->bar != 1
        || seed->opened != 1 || seed->price != 80)
        return report("NOT COMPARED", label, a);
    // Derived, not measured: at 240 per contract, 825 buys 3.25 in quarter
    // steps and 4.25% of 20,080 buys 3.5. The turn itself closes the seed.
    const double contracts = a == Amount::Cash ? 3.25 : 3.5;
    const auto* next = p.only_fill("next");
    const bool ok = p.fills.size() == 2 && !close && !p.parent && next && next->incarnation == p.original
        && next->ordinal > seed->ordinal && next->bar == 2 && next->price == 80
        && next->closed == 1 && next->opened == -contracts
        && p.live_position_size() == -contracts;
    return report(ok ? "PASS" : "FAIL", label, a);
}

class AddBeforeClose final : public Host {
public:
    AddBeforeClose(Amount a, bool all) : Host(a), all(all) {
        auto& config = fixture_configuration();
        config.commission_type = static_cast<int>(pineforge::CommissionType::CASH_PER_CONTRACT);
        config.commission_value = 0.05;
    }
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0 || last_bar == 1) entry("L", true);
        if (last_bar != 1) return;
        if (all) strategy_close_all();
        else strategy_close("");
    }
    const bool all;
};

bool whole_close_leaves_the_pending_add(Amount a, bool all) {
    AddBeforeClose p(a, all);
    const bool done = p.completed({flat(0, 100), bar(1, 100, 120, 100, 120),
                                   flat(2, 120), flat(3, 120)});
    // Floor to quarter lots at each call. A lot costs 100 * 2, then 120 * 2.
    // Cash: 825 / 200 gives 4 and 825 / 240 gives 3.25.
    // A percentage of the equity leaves room for the fee, whether it is the
    // default or comes with the call: 850 / 200.05 gives 4, then 4.25% of
    // (20,000 + 4 * 40 - 4 * 0.05) / 240.05 gives 3.5.
    // Recorded on TradingView for the default percent size with a cash fee.
    // Derived, not measured, for the size that comes with the call.
    const double held = 4;
    const double added = a == Amount::Cash ? 3.25 : 3.5;
    const auto* close = p.only_fill(all ? "__close__" : "__pine_close_all");
    const Fill* seed = nullptr;
    const Fill* add = nullptr;
    for (const auto& fill : p.fills) {
        if (fill.id == "L" && fill.bar == 1) seed = &fill;
        if (fill.id == "L" && fill.bar == 2) add = &fill;
    }
    // Derived from the order model, not measured for this probe: at one price the buy fills first, so the add precedes the close.
    const bool ok = done && p.fills.size() == 3 && seed && close && add
        && seed->opened == held && seed->ordinal < add->ordinal
        && add->closed == 0 && add->opened == added && add->ordinal < close->ordinal
        && close->bar == 2 && close->closed == held && close->opened == 0
        && p.live_position_size() == added;
    return report(ok ? "PASS" : "FAIL", all ? "close_all leaves the pending add"
                                            : "empty close leaves the pending add", a);
}
} // namespace

int main() {
    bool ok = true;
    for (bool all : {false, true}) {
        for (auto a : {Amount::Cash, Amount::Equity, Amount::DefaultEquity}) {
            ok &= whole_close_leaves_the_pending_add(a, all);
            ok &= check(a, all);
        }
    }
    return ok ? 0 : 1;
}
