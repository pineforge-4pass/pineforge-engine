#include "entry_amount_fixture.hpp"
#include "../src/source/order_link_run.hpp"

namespace pineforge::source {
struct OrderLinkTest {
    static order_machine::Ticket turn_place(const OrderLink& link, bool close_first) {
        const auto& orders = link.run_->machine.orders();
        if (orders.size() != (close_first ? 2U : 1U)) return 0;
        const auto& order = orders.back();
        return order.terms.key == "next" && order.side == order_machine::Side::Sell
            && order.price.kind == order_machine::Price::Market ? order.place : 0;
    }
};
} // namespace pineforge::source

namespace {
using namespace entry_amount;

enum class Close { All, Empty, Named };

class Probe final : public Host {
public:
    Probe(Amount a, Close call, bool close_first)
        : Host(a), call(call), close_first(close_first) {
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 0.0001);
    }
    void close_seed() {
        if (call == Close::All) strategy_close_all();
        else strategy_close(call == Close::Named ? "seed" : "");
    }
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("seed", true, missing, missing, 1);
        if (last_bar != 1) return;
        if (close_first) close_seed();
        entry("next", false);
        original = source::OrderLinkTest::turn_place(link_, close_first);
        if (!close_first) {
            close_seed();
            after_close = source::OrderLinkTest::turn_place(link_, false);
        }
    }
    const Close call;
    const bool close_first;
    std::uint64_t original = 0, after_close = 0;
};

bool check(Amount a, Close call, bool close_first) {
    Probe p(a, call, close_first);
    const bool done = p.completed({flat(0, 80), bar(1, 80, 120, 80, 120),
                                   flat(2, 80), flat(3, 80)});
    // docs/order-machine.md, "The Pine mapping". expectation corrected for the empty
    // id: Close position order -> strategy.close_0, because only close_all has the first.
    const char* id = call == Close::All ? "Close position order"
                                       : "Close entry(s) order strategy.close_0";
    const std::string label = std::string(close_first ? "close first / " : "entry first / ") + id
        + (call == Close::Empty ? " / empty id" : "");
    const auto* seed = p.only_fill("seed");
    const auto* close = p.only_fill(id);
    // The fill handle carries the queue place of the order that traded.
    if (!done || !p.original || !seed || seed->bar != 1
        || seed->opened != 1 || seed->price != 80) {
        std::fprintf(stderr, "NOT COMPARED %s / %s: complete %d/1 error '%s'/'' "
                     "next sell %d/1 unique seed %d/1 bar %d/1 opened %g/1 price %g/80\n",
                     label.c_str(), name(a), int(done), p.last_error().c_str(), int(p.original != 0),
                     int(seed != nullptr), seed ? seed->bar : -1, seed ? seed->opened : missing,
                     seed ? seed->price : missing);
        return false;
    }
    // Recorded on TradingView 2026-12-13 (order machine version 5, rule 18)
    // expectation corrected: 3.25 / 3.5 -> 6.875 / 7.0975, because one
    // point is worth one. At the call, 825 or 4.25% of (20,000 + 40)
    // buys these units at 120. The gap to 80 does not resize the order.
    const double contracts = (a == Amount::Cash ? 68750 : 70975) * 0.0001;
    const auto* next = p.only_fill("next");
    // Recorded on TradingView 2026-12-13 (order machine version 5, rule 7)
    // Only the first call can spend the seed in the projected position.
    const bool ok = next && next->incarnation == p.original
        && next->bar == 2 && next->price == 80 && next->opened == -contracts
        && (close_first
            ? p.fills.size() == 3 && close && seed->ordinal < close->ordinal
                && close->bar == 2 && close->price == 80 && close->closed == 1
                && close->opened == 0 && close->ordinal < next->ordinal && next->closed == 0
            : p.fills.size() == 2 && !close && p.after_close == p.original
                && seed->ordinal < next->ordinal && next->closed == 1)
        && p.live_position_size() == -contracts;
    return report(ok ? "PASS" : "FAIL", label.c_str(), a);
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
    // expectation corrected for the empty id: Close position order -> strategy.close_0, as above.
    const auto* close = p.only_fill(all ? "Close position order"
                                        : "Close entry(s) order strategy.close_0");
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
    for (auto a : {Amount::Cash, Amount::Equity, Amount::DefaultEquity}) {
        for (bool all : {false, true})
            ok &= whole_close_leaves_the_pending_add(a, all);
        for (auto call : {Close::All, Close::Empty, Close::Named})
            for (bool close_first : {false, true})
                ok &= check(a, call, close_first);
    }
    return ok ? 0 : 1;
}
