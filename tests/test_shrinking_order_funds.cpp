#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <optional>
#include <type_traits>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
namespace no = native_order;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();

// A script's ordinary order must leave a position the equity can carry at the
// higher of the two margin rates. Count the whole holding when the order is
// sent, even if a margin call trades first. Reductions marked as such and
// closes need no funds check. A program's order that only makes the position
// smaller is never asked for money, at market or at a price.
struct Book {
    const char* name;
    double held, long_percent, short_percent, capital, fee_per_unit, equity;
    double entry = 100;
    double liquidation = 0;
};

enum class Kind { Ordinary, Priced, Reduce, Close };

struct Cut {
    double units;
    bool fits;
};

struct Fill {
    bool margin;
    int bar;
    NativePathPhase phase;
    double price, opened, closed;
};

struct Observation {
    double held = missing, equity = missing;
    int placed = -1;
    std::optional<no::RequestRejectReason> reason;
    std::vector<Fill> fills;

    void record(const no::ExecutionAppliedEvent& e) {
        fills.push_back({e.definition->origin == no::RequestOrigin::KernelLiquidation,
                         e.interval_index(), e.cursor.point.path_phase, e.resolved_price,
                         e.opened_units, std::abs(e.closed_units)});
    }
};

struct Native final : NativeStrategyHost {
    const Book& book;
    Cut cut;
    Kind kind;
    Observation seen;

    Native(const Book& b, Cut c, Kind k) : book(b), cut(c), kind(k) {}

    NativeRunSpec setup() const {
        NativeRunSpec spec;
        spec.identity = {"shrinking order", 1};
        spec.input_tf = spec.script_tf = "1";
        spec.tickerid = "TEST:BOOK";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = book.capital;
        spec.price_tick = spec.point_value = spec.account_fx = 1;
        spec.quantity_grid = 1;
        spec.fee_kind = NativeFeeKind::CashPerUnit;
        spec.fee_value = book.fee_per_unit;
        auto& margin = spec.margin.emplace();
        margin.initial_long = book.long_percent / 100;
        margin.initial_short = book.short_percent / 100;
        if (book.liquidation) {
            margin.maintenance_long = margin.initial_long;
            margin.maintenance_short = margin.initial_short;
            margin.margin_call_multiple = 4;
            spec.close_execution = NativeCloseExecution::AfterCalculation;
        }
        return spec;
    }

    void on_native_bar(const Bar& bar, const NativeDecisionContext& ctx) override {
        if (ctx.coordinate.interval_index == 0) {
            no::Request seed{no::Transact{book.held}, "held", ""};
            if (book.liquidation) seed.trigger = no::Stop{book.entry};
            submit(seed);
        }
        if (ctx.coordinate.interval_index != 1) return;
        seen.held = physical_position().signed_units;
        seen.equity = native_marked_equity(bar.close);
        no::Request request{no::Transact{book.held > 0 ? -cut.units : cut.units}, "cut", ""};
        if (kind == Kind::Priced) request.trigger = no::Limit{100};
        if (kind == Kind::Reduce) request.intent = no::Reduce{no::ExplicitUnits{cut.units}};
        if (kind == Kind::Close) request.intent = no::HostSized{no::HostSizedKind::Close, std::nullopt};
        const auto result = submit(request);
        seen.placed = result.status == no::SubmitStatus::Accepted;
        seen.reason = result.reason;
    }

    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        auto terms = NativeStrategyHost::resolve_execution_terms(facts);
        if (std::holds_alternative<no::HostSized>(facts.definition->request.intent))
            terms.units = cut.units;
        return terms;
    }

    void on_native_applied(const no::ExecutionAppliedEvent& e, const NativeDecisionContext&) override {
        seen.record(e);
    }
};

struct Script final : source::PineStrategyHost {
    const Book& book;
    Cut cut;
    Kind kind;
    Observation seen;

    Script(const Book& b, Cut c, Kind k) : book(b), cut(c), kind(k) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = book.capital;
        config.margin_long = book.long_percent;
        config.margin_short = book.short_percent;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = book.fee_per_unit;
        config.process_orders_on_close = book.liquidation != 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar& bar) override {
        if (pine_bar_index() == 0)
            strategy_entry("held", book.held > 0, missing, book.liquidation ? book.entry : missing,
                           std::abs(book.held));
        if (pine_bar_index() != 1) return;
        seen.held = signed_position_size();
        seen.equity = native_marked_equity(bar.close);
        const int before = pending_order_count();
        switch (kind) {
        case Kind::Ordinary: strategy_order("cut", book.held < 0, cut.units); break;
        case Kind::Priced: strategy_order("cut", book.held < 0, cut.units, 100); break;
        case Kind::Reduce:
            // A marketable exit can only take units from the named holding.
            strategy_exit("cut", "held", 100, missing, missing, missing, missing, missing, "", cut.units);
            break;
        case Kind::Close: strategy_close("held", "", cut.units); break;
        }
        seen.placed = pending_order_count() - before;
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& e, const NativeDecisionContext&) override {
        seen.record(e);
    }
};

const char* name(Kind kind) {
    return kind == Kind::Ordinary ? "ordinary" : kind == Kind::Priced ? "priced"
         : kind == Kind::Reduce ? "reduce" : "close";
}

template<class Host>
bool check(const Host& host) {
    constexpr bool native = std::is_same_v<Host, Native>;
    const char* source = native ? "native" : "script";
    const auto& book = host.book;
    const auto& seen = host.seen;
    const double units = host.cut.units;
    const auto* kind = name(host.kind);
    // A program's call trades at the close, before the calculation there.
    // Source: docs/pages/native-engine.md: "A margin call trades at once, at the
    // price at which the account's look finds the shortage: ... a close".
    // expectation corrected: 20 held in the calculation -> 12. The script still holds 20.
    const double held = book.held - (native ? std::copysign(book.liquidation, book.held) : 0);
    if (host.last_run_status() || !host.last_error().empty() || host.script_bars_processed() != 3
        || seen.held != held || seen.equity != book.equity || seen.fills.empty()) {
        std::fprintf(stderr, "%s %s %s %g NOT COMPARED actual/expected: status %d/0 error '%s'/'' bars %lld/3 "
                     "held %g/%g equity %.17g/%.17g saw fill %d/1\n",
                     source, book.name, kind, units, host.last_run_status(), host.last_error().c_str(),
                     static_cast<long long>(host.script_bars_processed()), seen.held, held,
                     seen.equity, book.equity, int(!seen.fills.empty()));
        return false;
    }
    // expectation corrected: a program's cut of one or seven: refused at the
    // call -> trades, because it opens nothing (docs/pages/native-engine.md,
    // "Opening admission", and 1.16.0). The script's row stays.
    const bool asked = !native && (host.kind == Kind::Ordinary || host.kind == Kind::Priced);
    const bool trade = !asked || host.cut.fits;
    const int reason = seen.reason ? int(*seen.reason) : -1;
    const double position = host.physical_position().signed_units;
    const double remaining = std::abs(book.held) - book.liquidation - (trade ? units : 0);
    const double expected = std::copysign(remaining, book.held);
    const std::size_t count = 1 + (book.liquidation != 0) + trade;
    if (seen.placed != int(trade) || reason != -1 || position != expected
        || seen.fills.size() != count) {
        std::fprintf(stderr, "%s %s %s %g FAIL actual/expected: placed %d/%d reason %d/-1 "
                     "position %g/%g fills %zu/%zu; fill details NOT COMPARED\n",
                     source, book.name, kind, units, seen.placed, int(trade), reason,
                     position, expected, seen.fills.size(), count);
        return false;
    }
    const auto expect = [&](std::size_t i, bool margin, int bar, NativePathPhase phase,
                            double price, double opened, double closed) {
        const auto& f = seen.fills[i];
        if (f.margin == margin && f.bar == bar && f.phase == phase && f.price == price
            && f.opened == opened && f.closed == closed) return true;
        std::fprintf(stderr, "%s %s %s %g FAIL fill %zu actual/expected: margin %d/%d bar %d/%d "
                     "phase %d/%d price %g/%g opened %g/%g closed %g/%g\n",
                     source, book.name, kind, units, i, int(f.margin), int(margin), f.bar, bar,
                     int(f.phase), int(phase), f.price, price, f.opened, opened, f.closed, closed);
        return false;
    };
    using Phase = NativePathPhase;
    const bool same_close = book.liquidation != 0;
    const auto entry_phase = !same_close ? Phase::Open : book.held > 0 ? Phase::High : Phase::Low;
    if (!expect(0, false, 1, entry_phase, book.entry, book.held, 0)) return false;
    if (same_close && !expect(1, true, 1, Phase::Close, 100, 0, book.liquidation)) return false;
    return !trade || expect(count - 1, false, same_close ? 1 : 2,
                            same_close ? Phase::Close : Phase::Open, 100, 0, units);
}

bool run(const Book& book, std::initializer_list<Cut> cuts) {
    Bar bars[] = {{100, 100, 100, 100, 1, 60'000},
                  {100, 100, 100, 100, 1, 120'000},
                  {100, 100, 100, 100, 1, 180'000}};
    // Cross the entry stop on the way to the second extreme. Only the
    // return to 100 leaves the holding short of funds.
    if (book.liquidation)
        bars[1] = book.held > 0 ? Bar{100, 111, 99, 100, 1, 120'000}
                                : Bar{100, 101, 89, 100, 1, 120'000};
    bool ok = true;
    for (const auto cut : cuts) {
        for (auto kind : {Kind::Ordinary, Kind::Priced, Kind::Reduce, Kind::Close}) {
            if (cut.fits && kind != Kind::Ordinary) continue;
            // The call trades at the close. A price first works on the next bar.
            if (book.liquidation && kind == Kind::Priced) continue;
            Native native(book, cut, kind);
            const auto status = native.configure_native(native.setup()).status;
            if (status != NativeSetupStatus::Applied) {
                std::fprintf(stderr, "native %s %s %g NOT COMPARED: setup %d expected %d\n",
                             book.name, name(kind), cut.units, int(status), int(NativeSetupStatus::Applied));
                return false;
            }
            native.run(bars, 3);
            ok &= check(native);
            Script script(book, cut, kind);
            script.run(bars, 3, "1", "1");
            ok &= check(script);
        }
    }
    return ok;
}
} // namespace

int main() {
    // At 100 the entry fee leaves 2000 - 20*40 = 1200 or 1000 - 20*20 = 600.
    // The held side must fit after fees: 20 * 60 = 1200 or 20 * 25 = 500.
    // The higher rate on the cut still prices the remainder at 100 or 50.
    constexpr Cut far{1, false};   // 20-1 = 19: 1900 > 1200; 950 > 600.
    constexpr Cut over{7, false};  // 20-7 = 13: 1300 > 1200; 650 > 600.
    constexpr Cut tie{8, true};    // 20-8 = 12: 1200 = 1200; 600 = 600.
    constexpr Cut less{15, true};  // 20-15 = 5: 500 < 1200; 250 < 600.
    constexpr Cut flat{20, true};  // 20-20 = 0: no margin remains.
    // A refusal leaves the script all 20. An exempt order takes the same 1 or
    // 7, and so does every order of the program.
    bool ok = run({"long 60/100", 20, 60, 100, 2000, 40, 1200}, {far, over, tie, less, flat});
    ok &= run({"short 100/60", -20, 100, 60, 2000, 40, 1200}, {far, over, less, flat});
    ok &= run({"long 25/50", 20, 25, 50, 1000, 20, 600}, {far, over, tie, less, flat});
    ok &= run({"short 50/25", -20, 50, 25, 1000, 20, 600}, {far, over, tie, less, flat});

    // The call takes 8 first: 20-8 = 12, so rechecking the script's cut of 1
    // would wrongly admit it. An exempt cut leaves 11; a funded cut of 3 leaves 9.
    // Long: 1100 - 20*10 = 900. Call 4*((1000-900)/50) = 8. 19*50 > 900 > 17*50.
    ok &= run({"long call first", 20, 50, 25, 1100, 0, 900, 110, 8}, {{1, false}, {3, true}});
    // Short: 2000 - 20*10 = 1800. Call 4*((2000-1800)/100) = 8. 19*100 > 1800 > 17*100.
    ok &= run({"short call first", -20, 100, 100, 2000, 0, 1800, 90, 8}, {{1, false}, {3, true}});
    return ok ? 0 : 1;
}
