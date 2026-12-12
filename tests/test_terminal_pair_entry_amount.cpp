#include "entry_amount_fixture.hpp"
#include <pineforge/compat/pine/market_admission.hpp>
#include <variant>

namespace {
using namespace entry_amount;
enum class Book { BudgetFirst, BudgetSecond, ThreeEntries };

class Probe final : public Host {
public:
    Probe(Amount a, bool budget_buy, Book book)
        : Host(a, true, 0, 100), budget_buy(budget_buy), book(book) {
        if (book == Book::ThreeEntries) fixture_retain_all_events();
    }
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar != 0) return;
        if (book != Book::BudgetSecond) entry("budget", budget_buy);
        if (book == Book::ThreeEntries)
            strategy_entry("five", budget_buy, missing, missing, 5);
        strategy_entry("unit", !budget_buy, missing, missing, 1);
        if (book == Book::BudgetSecond) entry("budget", budget_buy);
        for (const auto& p : adapter_.fixture_pending_snapshots()) {
            if (p.staged || !p.snapshot.market_admission.observation()) continue;
            if (p.snapshot.source_id == "five") five_id = p.incarnation;
            if (p.snapshot.source_id == "unit") fixed_id = p.incarnation;
            if (p.snapshot.source_id != "budget") continue;
            original = p.incarnation;
            qualified = pineforge::compat::pine::explicit_qualification(p.snapshot.market_admission);
        }
        before = pending_order_count();
    }
    void on_native_applied_event(const no::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext& context) override {
        Host::on_native_applied_event(e, context);
        ordinary_close &= e.cursor.point.path_phase == pineforge::NativePathPhase::Close
            && e.cursor.point.provenance == pineforge::NativePriceProvenance::AfterCalculationClose;
    }
    const bool budget_buy;
    const Book book;
    int before = 0;
    bool qualified = false, ordinary_close = true;
    std::uint64_t fixed_id = 0, original = 0, five_id = 0;
};

bool check(Amount a, bool sell_first) {
    Probe p(a, !sell_first, Book::BudgetFirst);
    const bool done = p.completed({flat(0, 80), flat(1, 80)});
    const bool measured = done && p.before == 2 && p.original && p.fixed_id;
    const char* label = sell_first ? "budget sell then fixed buy" : "budget buy then fixed sell";
    const bool units = a == Amount::Fixed || a == Amount::UntypedUnits;
    bool ok = report(!measured ? "NOT COMPARED" : (p.qualified == units ? "PASS" : "FAIL"),
                     sell_first ? "sell qualification" : "buy qualification", a);
    // The second call transacts the projected opposite book plus its own
    // unit. At the close the buy fills first, whichever call came first:
    // after a sell it opens both, and the sell then closes its own units.
    // TradingView recorded this order for entries with fixed units. For cash
    // and percent amounts it is derived, not measured.
    const double contracts = a == Amount::Cash || units ? 5 : 5.25;
    const std::array<const Fill*, 2> observed{p.only_fill("budget"), p.only_fill("unit")};
    const auto matches = [&](const std::array<const Fill*, 2>& rows) {
        const auto& budget = *rows[0];
        const auto& unit = *rows[1];
        return budget.at_close(ClosePoint::AfterCalculation)
            && unit.at_close(ClosePoint::AfterCalculation) && p.fills.size() == 2
            && budget.price == 80 && budget.bar == 0 && unit.price == 80 && unit.bar == 0
            && budget.incarnation == p.original && unit.incarnation == p.fixed_id
            && (sell_first
                ? unit.ordinal < budget.ordinal && unit.opened == contracts + 1 && unit.closed == 0
                    && budget.closed == contracts && budget.opened == 0
                : budget.ordinal < unit.ordinal && budget.opened == contracts && budget.closed == 0
                    && unit.closed == contracts && unit.opened == -1)
            && p.live_position_size() == (sell_first ? 1 : -1);
    };
    const bool matched = measured && observed[0] && observed[1] && matches(observed);
    ok &= report(!measured ? "NOT COMPARED" : matched ? "PASS" : "FAIL", label, a);
    ok &= report(!matched ? "NOT COMPARED" : rejects_wrong_close(observed, matches) ? "PASS" : "FAIL",
                 sell_first ? "sell pair rejects changed fill coordinates"
                            : "buy pair rejects changed fill coordinates", a);
    return ok;
}

bool check_mixed(Amount a, bool buy, Book book) {
    const bool three = book == Book::ThreeEntries;
    const char* label = three
        ? (buy ? "budget buy, fixed buy, fixed sell" : "budget sell, fixed sell, fixed buy")
        : (buy ? "fixed sell then budget buy" : "fixed buy then budget sell");
    Probe p(a, buy, book);
    if (!p.completed({flat(0, 80), flat(1, 80)}) || !p.original || !p.fixed_id)
        return report("NOT COMPARED", label, a);

    // Each contract costs 80 * 2. The quarter-lot floor buys 5 from 825
    // or 5.25 from 4.25% of 20,000. A budget placed second reverses the
    // first contract. Placed first, it uses the only same-side opening slot.
    // The buy fills first. It carries the units of the sell called before
    // it, and the second fill closes what that leaves on the other side.
    // Derived for these amounts, not measured.
    const double size = a == Amount::Cash ? 5 : 5.25;
    const auto* budget = p.only_fill("budget");
    const auto* unit = p.only_fill("unit");
    bool ok = p.before == 2 && !p.five_id && budget && unit && p.fills.size() == 2 && p.ordinary_close
        && budget->incarnation == p.original && unit->incarnation == p.fixed_id
        && budget->price == 80 && unit->price == 80 && budget->bar == 0 && unit->bar == 0;
    if (ok && three) {
        // was engine-only; per the projected cap (#1141) the ignored add
        // gets no handle or fill refusal. Only the budget precedes the turn.
        for (const auto& event : p.native_events(0)) {
            if (!event.command) continue;
            if (const auto* accepted = std::get_if<no::AcceptedEvent>(&*event.command))
                ok &= accepted->request().label != "five";
            if (const auto* rejected = std::get_if<no::MatchRejectedEvent>(&*event.command))
                ok &= rejected->request().label != "five";
        }
        ok &= (buy ? budget->ordinal < unit->ordinal && budget->opened == size && budget->closed == 0
                         && unit->closed == size && unit->opened == -1
                   : unit->ordinal < budget->ordinal && unit->opened == size + 1 && unit->closed == 0
                         && budget->closed == size && budget->opened == 0)
            && p.live_position_size() == (buy ? -1 : 1);
    } else if (ok) {
        ok = (buy ? budget->ordinal < unit->ordinal && budget->opened == size + 1 && budget->closed == 0
                        && unit->closed == 1 && unit->opened == 0
                  : unit->ordinal < budget->ordinal && unit->opened == 1 && unit->closed == 0
                        && budget->closed == 1 && budget->opened == -size)
            && p.live_position_size() == (buy ? size : -size);
    }
    return report(ok ? "PASS" : "FAIL", label, a);
}
} // namespace

int main() {
    bool ok = true;
    for (bool sell_first : {false, true})
        for (auto a : {Amount::Cash, Amount::Equity, Amount::DefaultEquity, Amount::Fixed})
            ok &= check(a, sell_first);
    for (auto book : {Book::BudgetSecond, Book::ThreeEntries})
        for (bool buy : {false, true})
            for (auto a : {Amount::Cash, Amount::Equity}) ok &= check_mixed(a, buy, book);
    return ok ? 0 : 1;
}
