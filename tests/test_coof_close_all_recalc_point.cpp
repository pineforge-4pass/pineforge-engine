// A market close placed after a partial fill on a historical price path.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>

namespace {
using namespace pineforge;

constexpr double absent = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t bar_zero = 1'735'689'600'000LL;
constexpr std::int64_t interval = 900'000;
constexpr std::array<Bar, 5> tape{{
    {100, 100, 100, 100, 1000, bar_zero - interval}, // optional entry signal
    {100, 100, 100, 100, 1000, bar_zero},
    {100, 101,  99, 100, 1000, bar_zero + interval},
    {100, 124,  94, 112, 1000, bar_zero + 2 * interval},
    {112, 113, 111, 112, 1000, bar_zero + 3 * interval},
}};

class PartialThenClose final : public source::PineStrategyHost {
public:
    PartialThenClose(bool recalculate, bool other_legs, int close_bar)
        : other_legs_(other_legs), close_time_(bar_zero + close_bar * interval) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config{};
        config.calc_on_order_fills = recalculate;
        config.process_orders_on_close = false;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar& bar) override {
        if (pine_bar_index() == 0) strategy_entry("entry", true, absent, absent, 3.0);
        const double held = signed_position_size();
        if (held > 0) {
            const double avg = position_avg_price();
            if (held == 3) leg("first", avg + 5, avg - 40);
            if (other_legs_) {
                if (held >= 2) leg("second", held == 2 ? avg + 12 : absent, avg - 40);
                leg("runner", absent, held == 1 ? avg + 6 : avg - 40);
            }
        }
        if (bar.timestamp == close_time_) strategy_close_all();
    }

    double remaining() const { return signed_position_size(); }

private:
    void leg(const char* id, double limit, double stop) {
        strategy_exit(id, "entry", limit, stop, absent, absent, absent, 100.0, {}, 1.0);
    }

    bool other_legs_;
    std::int64_t close_time_;
};

struct Exit { const char* id; int bar; double price, qty; };

bool check(const char* name, bool recalculate, bool other_legs, int close_bar,
           std::initializer_list<Exit> expected) {
    PartialThenClose host(recalculate, other_legs, close_bar);
    // Start one bar earlier for the quiet-bar close, so its entry is already held.
    const int setup = close_bar == 1 ? 1 : 0;
    const int start = 1 - setup;
    host.run(tape.data() + start, static_cast<int>(tape.size()) - start, "15", "15");
    if (host.last_run_status() != 0 || !host.last_error().empty()) {
        std::fprintf(stderr, "%s NOT COMPARED: expected status 0 and no error, got %d: %s\n",
                     name, host.last_run_status(), host.last_error().c_str());
        return false;
    }
    const int count = host.trade_count();
    const bool aligned = count == static_cast<int>(expected.size());
    if (!aligned)
        std::fprintf(stderr, "FAIL %s: expected %zu trades, got %d; sequence NOT COMPARED\n",
                     name, expected.size(), count);
    bool ok = aligned;
    for (int i = 0; i < count; ++i) {
        const Trade& t = host.get_trade(i);
        if (aligned) {
            const Exit& e = expected.begin()[i];
            if (t.entry_id == "entry" && t.is_long && t.entry_bar_index == 1
                && t.entry_price == 100 && !t.open_at_end && t.exit_id == e.id
                && t.exit_bar_index == e.bar + setup && t.exit_price == e.price
                && t.qty == e.qty) continue;
            std::fprintf(stderr, "FAIL %s trade %d: expected long entry on input bar 1 at 100,"
                         " %s %g on input bar %d at %g\n", name, i, e.id, e.qty,
                         e.bar + setup, e.price);
        }
        std::fprintf(stderr, "%s trade %d: entry='%s' bar=%d price=%g long=%d;"
                     " exit='%s' bar=%d price=%g qty=%g open=%d\n",
                     name, i, t.entry_id.c_str(), t.entry_bar_index, t.entry_price, t.is_long,
                     t.exit_id.c_str(), t.exit_bar_index, t.exit_price, t.qty, t.open_at_end);
        ok = false;
    }
    if (host.remaining() != 0.0) {
        std::fprintf(stderr, "FAIL %s: expected flat, got %g units\n", name, host.remaining());
        ok = false;
    }
    if (ok) std::printf("PASS %s\n", name);
    return ok;
}
} // namespace

int main() {
    // Bar 1 opens three at 100. Bar 2 runs 100 -> 94 -> 124 -> 112: the
    // resting first limit sells one at 105. Its fill adds a 112 limit and
    // a market close. Both reach the high; the close takes both units at 124.
    bool ok = check("close competes with gained limit", true, true, 2,
                    {{"first", 2, 105, 1}, {"Close position order", 2, 124, 2}});
    // Without either sibling, the same 105 fill leaves two for the next
    // point, 124. No other exit can account for them.
    ok &= check("close alone after fill", true, false, 2,
                {{"first", 2, 105, 1}, {"Close position order", 2, 124, 2}});
    // Without fill recalculation, bar 1's close arms the 105 limit. It
    // sells one on bar 2. Only the closing calculation can issue the market
    // close and add the 112 limit; the new leg is queued behind the close.
    // Bar 3 opens at 112 and the close takes both remaining units there.
    ok &= check("bar close with fill recalculation off", false, true, 2,
                {{"first", 2, 105, 1}, {"Close position order", 3, 112, 2}});
    // The extra signal bar puts the entry fill at bar 0's open. Bar 1's
    // 99..101 reaches neither 60 nor 105: its only close_all is at its
    // close. All three sell at bar 2's open of 100 before the rise to 124.
    ok &= check("bar close without a fill", true, true, 1, {{"Close position order", 2, 100, 3}});
    return ok ? 0 : 1;
}
