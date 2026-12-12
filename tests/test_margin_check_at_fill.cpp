#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Phase = NativePathPhase;
constexpr double market = std::numeric_limits<double>::quiet_NaN();

struct Terms {
    double capital;
    double margin = 50;
    double fee = 0;
    int slip = 0;
    double step = 1;
    double tick = 1;
    double point = 1;
    bool at_close = false;
};

struct Entry {
    int bar;
    double units;
    double price;
    double stop = market;
};

struct Call {
    int bar;
    Phase phase;
    double units;
    double price;
};

class Book final : public source::PineStrategyHost {
public:
    Book(Terms terms, std::initializer_list<Entry> orders) : orders_(orders) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = terms.capital;
        config.margin_long = config.margin_short = terms.margin;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
        config.commission_value = terms.fee;
        config.slippage = terms.slip;
        config.process_orders_on_close = terms.at_close;
        config.pyramiding = static_cast<int>(orders.size());
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(terms.tick);
        set_syminfo_pointvalue(terms.point);
        if (terms.step > 0) set_syminfo_metadata("qty_step", terms.step);
    }

    void on_source_bar(const Bar&) override {
        for (std::size_t i = 0; i < orders_.size(); ++i) {
            const auto& order = orders_[i];
            if (pine_bar_index() == order.bar)
                strategy_entry(std::to_string(i), order.units > 0, market, order.stop,
                               std::abs(order.units));
        }
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.opened_units != 0)
            openings.push_back({fill.interval_index(), fill.opened_units, fill.resolved_price});
    }

    void on_native_margin_call(const native_order::MarginCallEvent& event) override {
        calls.push_back({event.cursor.point.interval_index, event.cursor.point.path_phase,
                         event.units, event.mark});
    }

    std::vector<Entry> openings;
    std::vector<Call> calls;

private:
    std::vector<Entry> orders_;
};

Bar flat(double quote) { return {quote, quote, quote, quote, 1, 0}; }

bool check(const char* name, Terms terms, std::initializer_list<Entry> orders,
           std::vector<Bar> bars, std::initializer_list<Call> calls, double position,
           int closed_lots) {
    int count = 0;
    for (auto& bar : bars) bar.timestamp = ++count * 60'000;
    Book book(terms, orders);
    book.run(bars.data(), count, "1", "1");
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.script_bars_processed() != count || book.openings.size() != orders.size()) {
        std::fprintf(stderr, "%s NOT COMPARED: status %d/0, error '%s'/'', bars %lld/%d, "
                     "openings %zu/%zu\n", name, book.last_run_status(), book.last_error().c_str(),
                     static_cast<long long>(book.script_bars_processed()), count,
                     book.openings.size(), orders.size());
        return false;
    }
    std::size_t i = 0;
    for (const auto& order : orders) {
        const auto& got = book.openings[i++];
        const int bar = order.bar + !terms.at_close;
        if (got.bar != bar || got.units != order.units || got.price != order.price) {
            std::fprintf(stderr, "%s NOT COMPARED: opening %zu bar %d/%d, signed units "
                         "%.17g/%.17g, price %.17g/%.17g\n", name, i, got.bar, bar,
                         got.units, order.units, got.price, order.price);
            return false;
        }
    }
    if (book.calls.size() != calls.size() || book.trade_count() != closed_lots) {
        std::fprintf(stderr, "%s FAIL: calls %zu/%zu, closed lots %d/%d; details NOT COMPARED\n",
                     name, book.calls.size(), calls.size(), book.trade_count(), closed_lots);
        return false;
    }
    i = 0;
    for (const auto& want : calls) {
        const auto& got = book.calls[i++];
        if (got.bar != want.bar || got.phase != want.phase || got.units != want.units
            || got.price != want.price) {
            std::fprintf(stderr, "%s FAIL: call %zu bar %d/%d phase %d/%d units %.17g/%.17g "
                         "price %.17g/%.17g\n", name, i, got.bar, want.bar, int(got.phase),
                         int(want.phase), got.units, want.units, got.price, want.price);
            return false;
        }
    }
    if (book.live_position_size() != position) {
        std::fprintf(stderr, "%s FAIL: position %.17g/%.17g\n", name,
                     book.live_position_size(), position);
        return false;
    }
    return true;
}
} // namespace

int main() {
    bool ok = true;
    // Derived from the rule: 20 at half margin need 1000. The ticket
    // leaves 940, so 4 * floor(60 / 50) trades before the low.
    const std::vector<Bar> path{flat(100), {100, 102, 99, 100, 1, 0}};
    ok &= check("long open", {1000, 50, 3}, {{0, 20, 100}}, path,
                {{1, Phase::Open, 4, 100}}, 16, 1);
    ok &= check("short open", {1000, 50, 3}, {{0, -20, 100}}, path,
                {{1, Phase::Open, 4, 100}}, -16, 1);

    // Derived from the rule: 1.005 / .01 is just below 100.5 in binary.
    // The short is funded at 1, although the raw high would call a unit.
    ok &= check("half tick", {100, 100, 0, 0, 1, .01}, {{0, -100, 1}},
                {flat(1), {1, 1.005, 1, 1, 1, 0}}, {}, -100, 0);

    // Derived from the rule: a high of 104 costs the short 80 and raises
    // required margin by 40. Two steps fit in 120 / 52, hence eight.
    const std::vector<Bar> rise{flat(100), {100, 104, 100, 100, 1, 0}};
    ok &= check("high", {1000}, {{0, -20, 100}}, rise, {{1, Phase::High, 8, 104}}, -12, 1);
    ok &= check("undeclared step", {1000, 50, 0, 0, 0}, {{0, -20, 100}}, rise,
                {{1, Phase::High, 8, 104}}, -12, 1);

    // Derived from the rule: neither deficit buys a quarter of a unit.
    // One whole unit is taken, limited to the position still held.
    const std::vector<Bar> small{flat(100), {100, 101, 100, 100, 1, 0}};
    ok &= check("whole fallback", {200, 50, 0, 0, .25}, {{0, -4, 100}}, small,
                {{1, Phase::High, 1, 101}}, -3, 1);
    ok &= check("less than one", {25, 50, 0, 0, .25}, {{0, -.5, 100}}, small,
                {{1, Phase::High, .5, 101}}, 0, 1);

    // Derived from the rule: the turn at the open pays for five closed
    // and twenty opened. Equity after both tickets is 930, not 990.
    ok &= check("whole turn ticket", {1020, 50, 3}, {{0, -5, 100}, {1, 20, 100}},
                {flat(100), flat(100), flat(100)}, {{2, Phase::Open, 4, 100}}, 16, 2);

    // Derived from the rule: at the stop, only the new fee would put
    // the flat start under water. The following high covers that fee.
    const Bar through{90, 120, 90, 120, 1, 0};
    ok &= check("opening fee waits", {1000, 50, 3}, {{0, 20, 100, 100}},
                {flat(90), through}, {}, 20, 0);
    // Derived from the rule: 1085 - 30 - 100 - 30 leaves 925 at the
    // turn, before the new 60 fee. The covered high must take four;
    // omitting the closing fee gives one and charging both gives eight.
    ok &= check("turn waits", {1085, 50, 3}, {{0, -10, 90}, {1, 20, 100, 100}},
                {flat(90), flat(90), through}, {{2, Phase::High, 4, 120}}, 16, 2);

    // Derived from the rule: the first restore is below .01, leaving
    // 1.02 - 1. The next gap calls the whole remainder, including its
    // subtraction residue, without opening anything in the other direction.
    ok &= check("fractional tail", {102, 100, 0, 0, .01, .25}, {{0, -1.02, 100}},
                {flat(100), {100, 100.25, 100, 100, 1, 0}, flat(5000)},
                {{1, Phase::High, 1, 100.25}, {2, Phase::Open, 1.02 - 1, 5000}}, 0, 2);

    // Derived from the rule: open profit is -20 at the print. The long
    // lacks 94 and the short 90, each less than two units of margin.
    // Marking instead at the called price would take eight in both rows.
    ok &= check("slipped long", {1011, 50, 4.25, 1}, {{0, 20, 101}}, path,
                {{1, Phase::Open, 4, 99}}, 16, 1);
    ok &= check("slipped short", {1000, 50, 3.5, 1}, {{0, -20, 99}}, path,
                {{1, Phase::Open, 4, 101}}, -16, 1);

    // Derived from the rule: the close lacks 120, or two whole steps.
    // Recounting at the next open would call four or twelve instead.
    const Terms close{1000, 50, 6, 0, 1, 1, 1, true};
    ok &= check("smaller deficit", close, {{0, -20, 100}}, {flat(100), flat(99)},
                {{1, Phase::Open, 8, 99}}, -12, 1);
    ok &= check("larger deficit", close, {{0, -20, 100}}, {flat(100), flat(102)},
                {{1, Phase::Open, 8, 102}}, -12, 1);

    // Derived from the rule: neither ten-unit lot is short alone.
    // Together they lack 130 at the close. The gap changes the mark
    // but the eight units from that check still close against lot one.
    ok &= check("combined lots", {870, 50, 0, 0, 1, 1, 1, true},
                {{0, 10, 100}, {0, 10, 100}}, {flat(100), flat(104)},
                {{1, Phase::Open, 8, 104}}, 12, 1);

    // Derived from the rule: five contracts require 5000 against 3600.
    // At 100 the deficit spans fourteen price steps, capped at all five.
    // Both a higher and an equal next open take the entire batch at once.
    const Terms contracts{3600, 100, 0, 0, 1, 1, 10, true};
    const std::initializer_list<Entry> five{
        {0, 1, 100}, {0, 1, 100}, {0, 1, 100}, {0, 1, 100}, {0, 1, 100}};
    ok &= check("five at a gap", contracts, five, {flat(100), flat(101)},
                {{1, Phase::Open, 5, 101}}, 0, 5);
    ok &= check("five at a repeat", contracts, five, {flat(100), flat(100)},
                {{1, Phase::Open, 5, 100}}, 0, 5);

    // Derived from the rule: covering one would leave 49 * 101 = 4949
    // against equity of 4940 at the open. The lower prints are funded.
    const std::vector<Bar> recovery{flat(99), {100, 100, 99, 99, 1, 0}};
    ok &= check("unfunded remainder", {4990, 100, 0, 1}, {{0, -50, 99}},
                recovery, {}, -50, 0);

    // Derived from the rule: 4960 funds the same purchase. Before the
    // loss books, the remaining 49 marked at 101 have 5010 - 98 = 4912.
    // That deficit calls one at the next point, even after recovery.
    ok &= check("call fill waits", {5010, 100, 0, 1}, {{0, -50, 99}},
                {flat(99), {100, 101, 99, 99, 1, 0}},
                {{1, Phase::Open, 1, 101}, {1, Phase::Low, 1, 100}}, -48, 2);
    return ok ? 0 : 1;
}
