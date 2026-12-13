#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge;
namespace no = native_order;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1704067200000LL, minute = 60000;

void need(bool condition, const char* why) {
    if (!condition) throw std::runtime_error(why);
}

struct Case {
    const char* name;
    bool buy;
    double requested;  // fixed qty passed to strategy_entry
    double held;  // signed position at the gap
    bool placed_opposite = false;
    bool preopen_call = false;
};

class StopHost final : public source::PineStrategyHost {
public:
    explicit StopHost(Case c) : c(c) {
        source::PineStrategyConfig config;
        config.initial_capital = c.preopen_call ? 5000 : 10000;
        config.pyramiding = 2;
        config.slippage = c.preopen_call ? 0 : 1;
        config.close_entries_rule_any = true;
        if (c.preopen_call) {
            config.margin_long = config.margin_short = 50;
            config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            config.default_qty_value = 160;  // 1.6 * 5000 / 100 = 80
        }
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        need(i == bars_seen++, "missing or repeated script bar");
        if (i == 0 && !c.placed_opposite) {
            need(live_position_size() == 0 && closed_trade_count() == 0,
                 "expected a fresh flat book when requesting the fixed stop");
            place_stop();
        }
        if (i == 1) {
            need(live_position_size() == 0, "expected a flat book before placing the held entry");
            if (!c.placed_opposite) check_stop(false);
            if (c.preopen_call)
                strategy_entry("Held", true, na, 100);  // marketable buy stop, next chart open
            else
                strategy_entry("Held", c.held > 0, na, na, 80);
        }
        if (!c.preopen_call && i == 2) {
            need(live_position_size() == c.held, "held entry was not on the book before the gap");
            if (c.placed_opposite) place_stop();
            // Cover the held lot and any additions until the position turns.
            strategy_exit("Guard", "", c.held > 0 ? 140 : 60, na);
        }
        if (!c.preopen_call && i == 3) {
            check_stop(c.placed_opposite);
            strategy_order("Park", true, 1, 10);
            need(pending_order_count() == 3 && covered(0) == 80 && parked(),
                 "expected the stop, the original global limit and a resting buy");
        }
    }

    int check() const {
        need(last_error().empty() && last_run_status() == 0
             && bars_seen == (c.preopen_call ? 4 : 6) && stop_fills == 1,
             "incomplete run or missing stop fill");
        const bool keep = position_after_stop() * c.held > 0;
        bool ok = true;
        if (c.buy || c.preopen_call) {
            // Derived, not measured: the stop closes up to 80 units at the open.
            // The remaining position needs no margin cut, so only the stop closes a trade.
            if (closed_trade_count() != 1)
                throw std::runtime_error("expected 1 closed trade, got " + std::to_string(closed_trade_count()));
            const auto trade = closed_trade(0);
            ok = live_position_size() == position_after_stop()
                 && trade.exit_price == (c.buy ? 104.25 : 96) && trade.qty == (keep ? c.requested : 80);
            (ok ? std::cout : std::cerr) << (ok ? "PASS " : "FAIL ") << c.name
                << ": final position " << live_position_size() << ", closed " << trade.qty
                << " at " << trade.exit_price << '\n';
        }
        if (!c.preopen_call) {
            const bool guard_ok = kept_at_fill && guards_match() && parked()
                && live_position_size() == position_after_stop();
            (guard_ok ? std::cout : std::cerr) << (guard_ok ? "PASS " : "FAIL ") << c.name
                << ": covered units " << covered(0) + covered(1)
                << ", expected " << (keep ? -position_after_stop() : 0) << '\n';
            ok = ok && guard_ok;
        }
        return ok ? 0 : 1;
    }

private:
    double level() const { return c.buy ? 103 : 97; }
    double signed_request() const { return c.buy ? c.requested : -c.requested; }
    double position_after_stop() const {
        return c.placed_opposite ? signed_request() : c.held + signed_request();
    }
    void place_stop() { strategy_entry("Stop", c.buy, na, level(), c.requested); }

    pf_pending_order_v1_t pending(const char* id, int index = 0) const {
        const auto& view = pending_intent_view();
        for (int i = 0; i < view.size(); ++i) {
            pf_pending_order_v1_t row{};
            need(view.copy_v1(i, &row) == 0, "could not read pending order");
            if (std::string(row.id) == id && index-- == 0) return row;
        }
        return {};
    }

    void check_stop(bool opposite) {
        const auto row = pending("Stop");
        need(row.stop_price == level() && row.is_long == c.buy
             && row.qty == c.requested + (opposite ? 80 : 0),
             "wrong side, price or transaction size on the accepted stop");
    }

    // A global call has an empty scope and one working limit per lot,
    // in opening order.
    double covered(int index) const {
        const auto guard = pending("Guard", index);
        if (!guard.id[0]) return 0;
        need(!guard.from_entry[0] && guard.is_long == (c.held < 0)
             && guard.limit_price == (c.held > 0 ? 140 : 60),
             "wrong side or price on global limit");
        return guard.qty;
    }

    bool parked() const {
        const auto order = pending("Park");
        return order.is_long && order.qty == 1 && order.limit_price == 10;
    }

    bool guards_match() const {
        const bool keep = position_after_stop() * c.held > 0;
        const bool added = !c.buy && c.held < 0;
        return pending_order_count() == 1 + int(keep) + int(added)
            && covered(0) == (keep ? (added ? 80 : 80 - c.requested) : 0)
            && covered(1) == (added ? c.requested : 0);
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext& ctx) override {
        if (fill.request().label == "Held") {
            need(fill.interval_index() == 2 && fill.closed_units == 0 && fill.opened_units == c.held
                 && fill.resolved_price == (c.preopen_call ? 100 : 99.75)
                 && fill.cycle_before == 0 && fill.cycle_after > 0, "wrong original lot");
            held_fill = fill.ordinal;
            held_cycle = fill.cycle_after;
            return;
        }
        if (fill.request().label != "Stop") return;
        ++stop_fills;
        const double after = position_after_stop();
        const bool add = c.held < 0 && !c.buy;
        const bool same_side = after * c.held > 0;
        need(held_fill != 0 && held_fill < fill.ordinal
             && fill.interval_index() == (c.preopen_call ? 2 : 4)
             && ctx.sub_index == (c.preopen_call ? 1 : 0)
             && fill.cursor.point.path_phase == NativePathPhase::Open
             && fill.raw_price == (c.buy ? 104 : 96)
             && fill.closed_units == (add ? 0 : same_side ? c.requested : 80)
             && fill.opened_units == (add ? signed_request() : same_side ? 0 : after)
             && physical_position().signed_units == after && fill.cycle_before == held_cycle
             && (same_side ? fill.cycle_after == held_cycle : fill.cycle_after > held_cycle),
             "stop did not make the expected settlement at the gap");
        if (!c.preopen_call) kept_at_fill = parked() && guards_match();
    }

    Case c;
    std::uint64_t held_fill = 0;
    std::int64_t held_cycle = 0;
    int bars_seen = 0, stop_fills = 0;
    bool kept_at_fill = false;
};
} // namespace

int main() {
    const Case cases[] = {
        {"buy stop requested flat", true, 82, -80},
        {"sell stop requested flat", false, 82, 80, false, true},
        {"buy stop requested short", true, 2, -80, true},
        {"sell stop adds to short", false, 2, -80},
        {"buy stop only reduces short", true, 78, -80},
    };
    int status = 0;
    for (const auto& c : cases) {
        try {
            StopHost host(c);
            if (c.preopen_call) {
                std::array<Bar, 8> bars{};
                for (int i = 0; i < 8; ++i)
                    bars[i] = {100, 100, 100, 100, 1000, start + i * minute};
                bars[5] = {96, 98, 50, 96, 1000, bars[5].timestamp};
                host.run(bars.data(), 8, "1", "2", true, 4, MagnifierDistribution::ENDPOINTS);
            } else {
                std::array<Bar, 6> bars{};
                for (int i = 0; i < 6; ++i)
                    bars[i] = {100, 100, 100, 100, 1000, start + i * minute};
                bars[4] = c.buy ? Bar{104, 125, 102, 104, 1000, bars[4].timestamp}
                                : Bar{96, 98, 94, 96, 1000, bars[4].timestamp};
                host.run(bars.data(), 6);
            }
            if (!host.last_error().empty()) throw std::runtime_error(host.last_error());
            if (host.check() && status == 0) status = 1;
        } catch (const std::exception& e) {
            std::cerr << "NOT COMPARED " << c.name << ": " << e.what() << '\n';
            status = 2;
        }
    }
    return status;
}
