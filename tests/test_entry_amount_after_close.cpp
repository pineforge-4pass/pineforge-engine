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
    if (!done || !p.original || !seed || seed->bar != 1
        || seed->opened != 1 || seed->price != 80)
        return report("NOT COMPARED", label, a);
    // At the sending close, 825 / 240 floors to 3.25; 4.25% of 20,080
    // buys 3.5. The turn owns the close and leaves nothing for close_all.
    const double contracts = a == Amount::Cash ? 3.25 : 3.5;
    const auto* next = p.only_fill("next");
    const bool ok = p.fills.size() == 2 && !close && !p.parent && next && next->incarnation == p.original
        && next->ordinal > seed->ordinal && next->bar == 2 && next->price == 80
        && next->closed == 1 && next->opened == -contracts
        && p.live_position_size() == -contracts;
    return report(ok ? "PASS" : "FAIL", label, a);
}

class CashAddBeforeClose final : public Host {
public:
    explicit CashAddBeforeClose(bool all) : Host(Amount::Cash), all(all) {
        auto& config = fixture_configuration();
        config.default_qty_type = static_cast<int>(QtyType::CASH);
        config.default_qty_value = 825;
        config.commission_type = static_cast<int>(pineforge::CommissionType::CASH_PER_CONTRACT);
        config.commission_value = 0.05;
    }
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0 || last_bar == 1) strategy_entry("L", true);
        if (last_bar != 1) return;
        if (all) strategy_close_all();
        else strategy_close("");
    }
    const bool all;
};

bool whole_close_leaves_the_pending_cash_add(bool all) {
    CashAddBeforeClose p(all);
    const bool done = p.completed({flat(0, 100), bar(1, 100, 120, 100, 120),
                                   flat(2, 120), flat(3, 120)});
    // At two currency units per point, the two cash calls buy 4 and
    // 3.25 lots. Only the first has filled when the close is submitted.
    const auto* close = p.only_fill(all ? "__close__" : "__pine_close_all");
    const Fill* seed = nullptr;
    const Fill* add = nullptr;
    for (const auto& fill : p.fills) {
        if (fill.id == "L" && fill.bar == 1) seed = &fill;
        if (fill.id == "L" && fill.bar == 2) add = &fill;
    }
    const bool ok = done && p.fills.size() == 3 && seed && close && add
        && seed->opened == 4 && seed->ordinal < close->ordinal
        && close->bar == 2 && close->closed == 4 && close->opened == 0
        && close->ordinal < add->ordinal && add->closed == 0 && add->opened == 3.25
        && p.live_position_size() == 3.25;
    return report(ok ? "PASS" : "FAIL", all ? "close_all leaves the pending add"
                                            : "empty close leaves the pending add", Amount::Cash);
}
} // namespace

int main() {
    bool ok = true;
    for (bool all : {false, true}) {
        ok &= whole_close_leaves_the_pending_cash_add(all);
        for (auto a : {Amount::Cash, Amount::Equity, Amount::DefaultEquity})
            ok &= check(a, all);
    }
    return ok ? 0 : 1;
}
