#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include "order_link_replay.hpp"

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
// expectation corrected: three injected low doubles -> 7, 13, 13
// steps, because a real order cannot book a fraction of a step.
// The displayed sum still differs from the book (rule 18c).
constexpr double first = 7 * step, later = 13 * step;
constexpr double counted = 33 * step;
static_assert(first + later + later != counted);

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
        if (got.request().label != want.label || !got.terminal || liquidation != want.liquidation
            || got.closed_units != want.closed || got.opened_units != want.opened) {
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

    std::string working_key() const {
        const auto& orders = source::OrderLinkTest::active(link_).machine.orders();
        return orders.size() == 1 ? orders.front().terms.key.text() : std::string{};
    }

    // Derived from rule 18c, not measured. Let the three actual fills
    // establish the 33 steps on both sides of the settlement boundary.
    bool seed(int bar) {
        if (bar < 3) strategy_entry(std::to_string(bar), true, market, market, bar ? later : first);
        if (bar != 3) return false;
        const auto position = physical_position();
        seeded = position.lot_count == 3 && position.signed_units == counted;
        return seeded;
    }

    bool play(const char* name, std::vector<Bar> input, std::vector<Fill> tail,
              std::vector<double> trades = {first, later, later}) {
        run(input.data(), int(input.size()), "1", "1");
        if (!seeded) {
            std::fprintf(stderr, "%s NOT COMPARED: book seeded %d/1, status %d/0, error '%s'/''\n",
                         name, int(seeded), last_run_status(), last_error().c_str());
            return false;
        }
        std::vector<Fill> expected{{"0", 0, first}, {"1", 0, later}, {"2", 0, later}};
        expected.insert(expected.end(), tail.begin(), tail.end());
        return check(*this, name, int(input.size()), expected, trades);
    }

private:
    Script script_;
    bool seeded = false;
};

// L1. Derived, not measured: selling 38 steps spends 33 and opens five short.
bool turn() {
    Book book([](Book& b, int i) {
        if (b.seed(i)) b.strategy_entry("short", false, market, market, .5);
        if (i == 4) b.strategy_close_all();
    });
    return book.play("turn", bars(6), {{"short", counted, -.5}, {"Close position order", .5, 0}},
                     {first, later, later, .5});
}

// L2. Derived, not measured: one close spends all 33 steps. Three named
// closes spend seven, thirteen and thirteen, leaving the same empty book.
bool closes() {
    std::string position_key;
    Book all([&](Book& b, int i) {
        if (!b.seed(i)) return;
        b.strategy_close_all();
        position_key = b.working_key();
    });
    // A direct close_all fills and replaces by the position key.
    bool ok = all.play("whole close", bars(5), {{"Close position order", counted, 0}});
    // expectation corrected: __pine_close_all -> Close position order, because rule 5 names the order of a close_all.
    if (position_key != "Close position order") {
        std::fprintf(stderr, "whole close FAIL: key %s/Close position order\n", position_key.c_str());
        ok = false;
    }
    std::vector<std::string> keys;
    Book named([&](Book& b, int i) {
        b.seed(i);
        if (i == 3) b.strategy_close("0", "", market, market, false, 1);
        if (i == 4) b.strategy_close("1", "", market, market, false, 2);
        if (i == 5) b.strategy_close("2", "", market, market, false, 3);
        if (i >= 3 && i <= 5) keys.push_back(b.working_key());
    });
    // The fill names the site. The trade names the target.
    if (!named.play("named closes", bars(7), {{"Close entry(s) order strategy.close_0", first, 0},
                                              {"Close entry(s) order strategy.close_1", later, 0},
                                              {"Close entry(s) order strategy.close_2", later, 0}})) return false;
    if (keys.size() != 3) {
        std::fprintf(stderr, "named closes NOT COMPARED: working keys %zu/3\n", keys.size());
        return false;
    }
    // FIFO can still spend the right entry when the two equal cuts
    // swap targets. Check both the entry spent and the target requested.
    std::size_t next = 0;
    for (const auto& row : named.native_events(0)) {
        if (!row.command) continue;
        const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command);
        if (!fill || !fill->closed_units) continue;
        if (fill->closed_trade_count != 1 || fill->first_trade_index != next) {
            std::fprintf(stderr, "named closes NOT COMPARED: trades %zu/1, first index %zu/%zu\n",
                         fill->closed_trade_count, fill->first_trade_index, next);
            return false;
        }
        const auto trade = named.get_trade(static_cast<int>(fill->first_trade_index));
        const auto* lots = std::get_if<no::SelectedExposure>(&fill->scope);
        if (!lots || lots->incarnations.size() != 1) {
            std::fprintf(stderr, "named closes NOT COMPARED: close %zu selected lots %zu/1\n",
                         next, lots ? lots->incarnations.size() : 0);
            return false;
        }
        const auto entry = std::to_string(next);
        const auto key = "Close entry(s) order strategy.close_" + entry;
        if (keys[next] != key) {
            std::fprintf(stderr, "named closes FAIL: key %s/%s\n", keys[next].c_str(), key.c_str());
            return false;
        }
        const auto exit = "Close entry(s) order " + entry;
        if (trade.entry_id != entry || trade.exit_id != exit
            || lots->incarnations.front() != trade.entry_incarnation) {
            std::fprintf(stderr, "named closes FAIL: close %zu entry %s/%s, exit %s/%s, lot %llu/%llu\n",
                         next, trade.entry_id.c_str(), entry.c_str(), trade.exit_id.c_str(), exit.c_str(),
                         static_cast<unsigned long long>(lots->incarnations.front()),
                         static_cast<unsigned long long>(trade.entry_incarnation));
            return false;
        }
        ++next;
    }
    if (next != 3) {
        std::fprintf(stderr, "named closes NOT COMPARED: closing fills %zu/3\n", next);
        return false;
    }
    return ok;
}

// L3. Derived, not measured: at half margin the gap leaves 35 against
// 82.5 required. Four times the shortage covers all 33 steps in one call.
bool call() {
    Book book([](Book& b, int i) { b.seed(i); }, step, 200, 50);
    auto input = bars(5);
    input.back() = {50, 50, 50, 50, 1, 300'000};
    return book.play("margin", input, {{"Margin call 0", counted, 0, true}});
}

// The raw cut is five spacings above a tenth and the next buy is four
// above. The buy reads as a whole step. The cut does not, so it goes up to
// the next whole unit of the book.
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
    // expectation corrected: raw buy -> 0.1, because it contributes
    // 10,000,000 whole units.
    // expectation corrected: a cut of 0.1 -> 0.10000001, because "A close that
    // ends inside a lot goes up to the next whole unit", with a step as without
    // one (docs/pages/native-engine.md, "What a host gets from a quantity"). It
    // leaves 9,999,999 units of the first lot, and the sale spends 19,999,999.
    // expectation corrected: .8 -> .80000001, because 80,000,001
    // of the sale's 100,000,000 units open on the other side.
    // expectation corrected: a count times 1e-8 -> the count divided by 1e8,
    // because a size "reads as the `double` next to its decimal"
    // (docs/pages/native-engine.md, "How the account reckons").
    constexpr double sold = .10000001;
    constexpr double turned = .80000001;
    return check(host, "mixed", 6, {{"first", 0, .2}, {"cut", sold, 0},
                                    {"next", 0, .1}, {"across", .19999999, -turned},
                                    {"flat", turned, 0}},
                 {sold, .09999999, .1, turned});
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
                                      {"6", .375, .125}, {"Close position order", .125, 0}},
                 std::vector<double>(7, .125));
}
} // namespace

int main() {
    bool ok = turn();
    ok &= closes();
    ok &= call();
    ok &= mixed();
    ok &= percent();
    return ok ? 0 : 1;
}
