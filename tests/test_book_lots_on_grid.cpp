#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
namespace no = native_order;
constexpr double market = std::numeric_limits<double>::quiet_NaN();
constexpr double step = .1;
constexpr double lot = 11 * step - 4 * 0x1p-52;
constexpr double total = lot + lot + lot;
constexpr double counted = 33 * step;

std::vector<Bar> bars(int count) {
    std::vector<Bar> result;
    for (int i = 0; i < count; ++i)
        result.push_back({100, 100, 100, 100, 1, (i + 1) * 60'000LL});
    return result;
}

struct Fill {
    const char* label;
    double closed, opened;
    bool liquidation = false;
};

bool check(const NativeStrategyHost& host, const char* name, int count,
           const std::vector<Fill>& expected, const std::vector<double>& trades) {
    if (host.last_run_status() || !host.last_error().empty() || host.script_bars_processed() != count) {
        std::fprintf(stderr, "%s FAIL: status %d/0, error '%s'/'', bars %lld/%d; fills NOT COMPARED\n",
                     name, host.last_run_status(), host.last_error().c_str(),
                     static_cast<long long>(host.script_bars_processed()), count);
        return false;
    }
    std::vector<no::ExecutionAppliedEvent> fills;
    int refused = 0;
    for (const auto& row : host.native_events(0)) {
        if (!row.command) continue;
        if (std::holds_alternative<no::RejectedEvent>(*row.command)
            || std::holds_alternative<no::MatchRejectedEvent>(*row.command)) ++refused;
        if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command))
            fills.push_back(*fill);
    }
    const auto position = host.physical_position();
    if (refused || fills.size() != expected.size() || host.trade_count() != int(trades.size())
        || position.signed_units != 0 || position.lot_count != 0) {
        std::fprintf(stderr, "%s FAIL: refused %d/0, fills %zu/%zu, trades %d/%zu, held %.17g/0, "
                     "lots %zu/0; sequence NOT COMPARED\n", name, refused, fills.size(), expected.size(),
                     host.trade_count(), trades.size(), position.signed_units, position.lot_count);
        return false;
    }
    for (std::size_t i = 0; i < fills.size(); ++i) {
        const auto& got = fills[i];
        const auto& want = expected[i];
        const bool liquidation = got.definition->origin == no::RequestOrigin::KernelLiquidation;
        // A named close can take the FIFO boundary or its eleven-step
        // product. The trade below must still have the exact booked size.
        const bool closed = got.closed_units == want.closed
            || (want.closed == lot && got.closed_units == 11 * step);
        if (got.request().label != want.label || !got.terminal || liquidation != want.liquidation
            || !closed || got.opened_units != want.opened) {
            std::fprintf(stderr, "%s FAIL: fill %zu %s/%s, terminal %d/1, closed %.17g/%.17g, "
                         "opened %.17g/%.17g, liquidation %d/%d\n", name, i, got.request().label.c_str(),
                         want.label, int(got.terminal), got.closed_units, want.closed, got.opened_units,
                         want.opened, int(liquidation), int(want.liquidation));
            return false;
        }
    }
    for (int i = 0; i < host.trade_count(); ++i) {
        const double qty = host.get_trade(i).qty;
        if (qty != trades[i]) {
            std::fprintf(stderr, "%s FAIL: trade %d units %.17g/%.17g\n", name, i, qty, trades[i]);
            return false;
        }
    }
    return true;
}

class Book final : public source::PineStrategyHost {
public:
    using Script = std::function<void(Book&, int)>;

    Book(Script script, double grid = step, double capital = 1000, double margin = 100,
         double percent = 0) : script_(script) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.margin_long = config.margin_short = margin;
        config.pyramiding = 3;
        if (percent > 0) {
            config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            config.default_qty_value = percent;
        }
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", grid);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override { script_(*this, pine_bar_index()); }

    // Keep the three real opening handles. Supply another admitted spelling
    // of each lot, as explicit entry sizing would floor the low doubles.
    bool seed(int bar) {
        if (bar < 3) strategy_entry(std::to_string(bar), true, market, market, 1.1);
        if (bar != 3) return false;
        if (pyramid_entries_.size() != 3) return false;
        for (auto& entry : pyramid_entries_) entry.qty = lot;
        position_qty_ = total;
        seeded = true;
        return true;
    }

    bool play(const char* name, std::vector<Bar> input, std::vector<Fill> tail,
              std::vector<double> trades = {lot, lot, lot}) {
        run(input.data(), int(input.size()), "1", "1");
        if (!seeded) {
            std::fprintf(stderr, "%s NOT COMPARED: book seeded %d/1, status %d/0, error '%s'/''\n",
                         name, int(seeded), last_run_status(), last_error().c_str());
            return false;
        }
        std::vector<Fill> expected{{"0", 0, 1.1}, {"1", 0, 1.1}, {"2", 0, 1.1}};
        expected.insert(expected.end(), tail.begin(), tail.end());
        return check(*this, name, int(input.size()), expected, trades);
    }

private:
    Script script_;
    bool seeded = false;
};

// Derived, not measured: each 1.0999999999999992 is four ulps low, still
// eleven steps. The sum 3.2999999999999976 is six ulps below 3.3000000000000003.
bool drifted() {
    if (no::quantity_on_grid(lot, step) && !no::quantity_on_grid(total, step)
        && total == 3.2999999999999976 && counted == 3.3000000000000003) return true;
    std::fprintf(stderr, "book NOT COMPARED: lot on grid %d/1, sum on grid %d/0, "
                 "sum %.17g/3.2999999999999976, product %.17g/3.3000000000000003\n",
                 int(no::quantity_on_grid(lot, step)), int(no::quantity_on_grid(total, step)),
                 total, counted);
    return false;
}

// L1. Derived, not measured: selling 38 steps spends 33 and opens five short.
bool turn() {
    Book book([](Book& b, int i) {
        if (b.seed(i)) b.strategy_entry("short", false, market, market, .5);
        if (i == 4) b.strategy_close_all();
    });
    return book.play("turn", bars(6), {{"short", counted, -.5}, {"__close__", .5, 0}},
                     {lot, lot, lot, .5});
}

// L2. Derived, not measured: one close spends all 33 steps. Three named
// closes each spend eleven, leaving the same empty book.
bool closes() {
    Book all([](Book& b, int i) {
        if (b.seed(i)) b.strategy_close_all();
    });
    bool ok = all.play("whole close", bars(5), {{"__close__", counted, 0}});
    Book named([](Book& b, int i) {
        b.seed(i);
        if (i >= 3 && i < 6) b.strategy_close(std::to_string(i - 3));
    });
    ok &= named.play("named closes", bars(7), {{"__close__0", lot, 0},
                                               {"__close__1", lot, 0},
                                               {"__close__2", lot, 0}});
    return ok;
}

// L3. Derived, not measured: at half margin the gap leaves 35 against
// 82.5 required. Four times the shortage covers all 33 steps in one call.
bool call() {
    Book book([](Book& b, int i) { b.seed(i); }, step, 200, 50);
    auto input = bars(5);
    input.back() = {50, 50, 50, 50, 1, 300'000};
    return book.play("margin", input, {{"__margin_call__", counted, 0, true}});
}

// L4. Derived, not measured: a host-sized cut leaves the first lot five
// ulps low. Its neighbour is four high. Their sum rounds to .2, but the
// order's low part still belongs to the opening: .8000000000000002, not .8.
class Mixed final : public NativeStrategyHost {
public:
    static constexpr double cut = step + 5 * 0x1p-56;
    static constexpr double next = step + 4 * 0x1p-56;

    no::ExecutionTerms resolve_execution_terms(const NativeExecutionTermsFacts& facts) const override {
        if (facts.definition->request.label == "cut")
            return {facts.default_resolved_price, cut, no::OpeningShape::Transact,
                    no::ExecutionGridPolicy::ExplicitUnits};
        return {facts.default_resolved_price, std::nullopt, no::OpeningShape::Transact};
    }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        const int i = bar_++;
        if (i == 0) submit({no::Transact{.2}, "first", ""});
        if (i == 1) submit({no::HostSized{no::HostSizedKind::Close, std::nullopt}, "cut", ""});
        if (i == 2) submit({no::Transact{next}, "next", ""});
        if (i == 3) submit({turn_order(), "across", ""});
        if (i == 4) submit({no::Flatten{}, "flat", ""});
    }

    static no::Transact turn_order() { return no::Transact::sum(-.8, -(.2 + 0x1p-54)); }

private:
    int bar_ = 0;
};

bool mixed() {
    constexpr double rest = .2 - Mixed::cut;
    constexpr double sum = rest + Mixed::next;
    constexpr double opening = .8000000000000002;
    const auto order = Mixed::turn_order();
    if (no::quantity_on_grid(rest, step) || !no::quantity_on_grid(Mixed::next, step)
        || sum != .2 || order.signed_units != -1 || order.roundoff != -0x1p-53
        || sum + opening <= 1) {
        std::fprintf(stderr, "mixed NOT COMPARED: lot grids %d/0 and %d/1, sum %.17g/.2, "
                     "order %.17g/-1, tail %a/-0x1p-53, recombined %.17g/>1\n",
                     int(no::quantity_on_grid(rest, step)), int(no::quantity_on_grid(Mixed::next, step)),
                     sum, order.signed_units, order.roundoff, sum + opening);
        return false;
    }
    Mixed host;
    NativeRunSpec spec;
    spec.identity = {"mixed", 1};
    spec.input_tf = spec.script_tf = "1";
    spec.tickerid = "AAA:XXX";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.initial_capital = 1000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = .01;
    spec.quantity_grid = step;
    spec.event_retention = NativeEventRetention::Full;
    const auto setup = host.configure_native(spec);
    if (setup.status != NativeSetupStatus::Applied) {
        std::fprintf(stderr, "mixed NOT COMPARED: setup %d/%d\n", int(setup.status),
                     int(NativeSetupStatus::Applied));
        return false;
    }
    const auto input = bars(6);
    host.run(input.data(), int(input.size()));
    return check(host, "mixed", 6, {{"first", 0, .2}, {"cut", Mixed::cut, 0},
                                    {"next", 0, Mixed::next}, {"across", sum, -opening},
                                    {"flat", opening, 0}},
                 {Mixed::cut, rest, Mixed::next, opening});
}

// L5. Derived, not measured: one eighth of equity buys 125 steps.
// The first turn starts the second run of three entries. Turn again and close.
bool percent() {
    Book book([](Book& b, int i) {
        if (i < 7) b.strategy_entry(std::to_string(i), i < 3 || i == 6);
        if (i == 7) b.strategy_close_all();
    }, .001, 100, 100, 12.5);
    const auto input = bars(9);
    book.run(input.data(), int(input.size()), "1", "1");
    return check(book, "percent", 9, {{"0", 0, .125}, {"1", 0, .125}, {"2", 0, .125},
                                      {"3", .375, -.125}, {"4", 0, -.125}, {"5", 0, -.125},
                                      {"6", .375, .125}, {"__close__", .125, 0}},
                 std::vector<double>(7, .125));
}
} // namespace

int main() {
    if (!drifted()) return 1;
    bool ok = turn();
    ok &= closes();
    ok &= call();
    ok &= mixed();
    ok &= percent();
    return ok ? 0 : 1;
}
