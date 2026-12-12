#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <functional>
#include <limits>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
namespace no = native_order;
constexpr double market = std::numeric_limits<double>::quiet_NaN();

struct Fill {
    const char* label;
    int bar;
    double closed, opened;
    double order = 0;
};

class Book final : public source::PineStrategyHost {
public:
    using Script = std::function<void(Book&, int)>;

    Book(double step, Script script, double capital = 1'000'000, double percent = 0)
        : script_(script), step_(step) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = capital;
        config.pyramiding = 1;
        config.process_orders_on_close = false;
        if (percent > 0) {
            config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            config.default_qty_value = percent;
        }
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(.01);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", step);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        script_(*this, pine_bar_index());
    }

    // Supply the same whole lot one ulp high without changing its identity.
    void seed_units(double units) {
        if (pyramid_entries_.size() == 1)
            position_qty_ = pyramid_entries_.front().qty = units;
    }

    bool check(const char* name, const std::vector<Fill>& expected, double price = 100) {
        const int count = expected.back().bar + 1;
        std::vector<Bar> bars(count, Bar{price, price, price, price, 1, 0});
        for (int i = 0; i < count; ++i) bars[i].timestamp = (i + 1) * 60'000;
        run(bars.data(), count, "1", "1");
        if (last_run_status() || !last_error().empty() || script_bars_processed() != count) {
            std::fprintf(stderr, "%s FAIL: status %d/0, error '%s'/'', bars %lld/%d; "
                         "fills NOT COMPARED\n", name, last_run_status(), last_error().c_str(),
                         static_cast<long long>(script_bars_processed()), count);
            return false;
        }
        std::vector<no::ExecutionAppliedEvent> fills;
        int refused = 0;
        for (const auto& row : native_events(0)) {
            if (!row.command) continue;
            if (std::holds_alternative<no::RejectedEvent>(*row.command)
                || std::holds_alternative<no::MatchRejectedEvent>(*row.command)) ++refused;
            if (const auto* fill = std::get_if<no::ExecutionAppliedEvent>(&*row.command))
                fills.push_back(*fill);
        }
        const auto book = physical_position();
        if (refused || fills.size() != expected.size() || trade_count() != int(expected.size()) - 1
            || book.signed_units != 0 || book.lot_count != 0) {
            std::fprintf(stderr, "%s FAIL: refused %d/0, fills %zu/%zu, trades %d/%zu, "
                         "held %.17g/0, lots %zu/0; sequence NOT COMPARED\n", name, refused,
                         fills.size(), expected.size(), trade_count(), expected.size() - 1,
                         book.signed_units, book.lot_count);
            return false;
        }
        const auto whole = [&](double q) { return q == 0 || no::quantity_on_grid(q, step_); };
        for (std::size_t i = 0; i < fills.size(); ++i) {
            const auto& got = fills[i];
            const auto& want = expected[i];
            if (got.request().label != want.label || got.interval_index() != want.bar
                || got.cursor.point.path_phase != NativePathPhase::Open
                || got.closed_units != want.closed || got.opened_units != want.opened
                || !whole(got.closed_units) || !whole(got.opened_units)) {
                std::fprintf(stderr, "%s FAIL: fill %zu %s/%s, bar %d/%d, phase %d/%d, "
                             "closed %.17g/%.17g, opened %.17g/%.17g\n", name, i,
                             got.request().label.c_str(), want.label, got.interval_index(), want.bar,
                             int(got.cursor.point.path_phase), int(NativePathPhase::Open),
                             got.closed_units, want.closed, got.opened_units, want.opened);
                return false;
            }
            const auto* before = std::get_if<no::RemainingProjectionUnits>(&got.remaining_before);
            const auto* after = std::get_if<no::RemainingProjectionUnits>(&got.remaining_after);
            const auto* allowance = std::get_if<no::AllowanceUnits>(&got.allowance_after);
            const double requested = before ? before->q : market;
            if (!before || !after || !allowance || !got.terminal || got.filled_working != requested
                || (want.order != 0 && requested != want.order)
                || after->q != 0 || allowance->left != 0) {
                std::fprintf(stderr, "%s FAIL: fill %zu terminal %d/1, charged %.17g/%.17g, order %.17g/%.17g, "
                             "remaining %.17g/0, allowance %.17g/0\n", name, i, int(got.terminal),
                             got.filled_working, requested, requested, want.order ? want.order : requested,
                             after ? after->q : market, allowance ? allowance->left : market);
                return false;
            }
            if (!i) continue;
            const auto trade = get_trade(int(i) - 1);
            const auto& prior = expected[i - 1];
            if (trade.entry_id != prior.label || trade.exit_id != want.label
                || trade.is_long != (prior.opened > 0) || trade.qty != want.closed) {
                std::fprintf(stderr, "%s FAIL: trade %zu %s/%s to %s/%s, long %d/%d, "
                             "qty %.17g/%.17g\n", name, i - 1, trade.entry_id.c_str(), prior.label,
                             trade.exit_id.c_str(), want.label, int(trade.is_long),
                             int(prior.opened > 0), trade.qty, want.closed);
                return false;
            }
        }
        return true;
    }

private:
    Script script_;
    double step_;
};

bool twice(const char* name, bool first_long, double step, double seed, double order,
           int across, int back, double held) {
    const double side = first_long ? 1 : -1;
    Book book(step, [=](Book& b, int bar) {
        if (bar == 0) b.strategy_order("first", first_long, seed);
        if (bar == 1) {
            if (held != seed) b.seed_units(held);
            b.strategy_order("across", !first_long, order);
        }
        if (bar == 2) b.strategy_order("back", first_long, order);
        if (bar == 3) b.strategy_close("back");
    });
    return book.check(name, {{"first", 1, 0, side * seed},
                             {"across", 2, held, -side * across * step, order},
                             {"back", 3, across * step, side * back * step, order},
                             {"__close__back", 4, back * step, 0}});
}

// T9: the whole off-grid lot and explicit off-grid reduction are already
// pinned by test_native_unrepresentable_refusal and test_native_execution_terms.

// T10. Recorded on TradingView as program "mixed" 173 of the order machine
// tables (the table of 2026-12-13): from 332.64 short, A buys 332.83 and
// keeps 0.19 long. B sells 332.83, closing A and opening 332.64 short.
// Entry takes the opening part; the host adds the projected opposite lot.
bool recorded() {
    constexpr double step = .0001;
    Book book(step, [](Book& b, int bar) {
        if (bar == 0) b.strategy_entry("seed", false, market, market, 332.64);
        if (bar == 1) {
            b.strategy_entry("A", true, market, market, .19);
            b.strategy_entry("B", false, market, market, 332.64);
            b.strategy_close("A");
            b.strategy_close("B");
        }
        // The named close can claim B once its opening has filled.
        if (bar == 2) b.strategy_close("B");
    });
    // A counts the held short in whole steps before adding its own size, the
    // amount its fill charges: 3328300 steps, one bit above 332.83, which
    // still reads 332.83 as recorded. B's amount is the recorded value.
    return book.check("T10", {{"seed", 1, 0, -332.64},
                              {"A", 2, 332.64, 1900 * step, 3328300 * step},
                              {"B", 2, 1900 * step, -3326400 * step, 332.83},
                              {"__close__B", 3, 3326400 * step, 0}});
}

// T11. Derived, not measured: half the equity at a constant price buys
// 9 or 3 steps respectively. Six turns spend the entire request each time.
bool percent(const char* name, double step, double capital, double initial, int steps) {
    Book book(step, [](Book& b, int bar) {
        if (bar <= 6) b.strategy_entry(bar % 2 ? "long" : "short", bar % 2 != 0);
        if (bar == 7) b.strategy_close("short");
    }, capital, 50);
    const double lot = steps * step;
    std::vector<Fill> fills{{"short", 1, 0, -initial}};
    for (int i = 1; i <= 6; ++i)
        fills.push_back({i % 2 ? "long" : "short", i + 1, i == 1 ? initial : lot,
                         i % 2 ? lot : -lot});
    fills.push_back({"__close__short", 8, lot, 0});
    return book.check(name, fills, 10'000);
}
} // namespace

int main() {
    // T1/T5. Derived, not measured: short/long first, .3 - .1 gives
    // .19999999999999998; two tenths give .2.
    bool ok = twice("T1", false, .1, .1, .3, 2, 1, .1);
    ok &= twice("T5", true, .1, .1, .3, 2, 1, .1);
    // T2/T6. Derived, not measured: short/long first, .06 - .05 gives
    // .009999999999999995; one hundredth gives .01.
    ok &= twice("T2", false, .01, .05, .06, 1, 5, .05);
    ok &= twice("T6", true, .01, .05, .06, 1, 5, .05);
    // T3/T7. Derived, not measured: short/long first, .009 - .008 gives
    // .0009999999999999992; one thousandth gives .001.
    ok &= twice("T3", false, .001, .008, .009, 1, 8, .008);
    ok &= twice("T7", true, .001, .008, .009, 1, 8, .008);
    // T4/T8. Derived, not measured: short/long first, 3 - 2.0000000000000004
    // gives .9999999999999996; one whole step gives 1.
    const double high = std::nextafter(2.0, 3.0);
    ok &= twice("T4", false, 1, 2, 3, 1, 2, high);
    ok &= twice("T8", true, 1, 2, 3, 1, 2, high);
    ok &= recorded();
    ok &= percent("T11 thousandths", .001, 190, .009, 9);
    ok &= percent("T11 ten-thousandths", .0001, 7, .0003, 3);
    return ok ? 0 : 1;
}
