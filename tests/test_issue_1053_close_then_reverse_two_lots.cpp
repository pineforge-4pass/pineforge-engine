// Issue #1053: with two same-side lots open under pyramiding=3, a named
// strategy.close of one lot followed by an opposite strategy.entry closes the
// first lot and reverses the remaining lot into a one-unit opposite position,
// matching TradingView (2026-12-02) in both directions, with or without the magnifier.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1794787200000LL;
constexpr std::int64_t kSubMs = 300000LL;
constexpr std::int64_t kChartMs = 900000LL;

struct Case {
    const char* name;
    bool seed_long;
    bool magnified;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 3;
        cfg.process_orders_on_close = false;
        cfg.calc_on_order_fills = false;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 0.001);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("base", c_.seed_long);
        if (i == 1) strategy_entry("extra", c_.seed_long);
        if (i == 3) {
            before_pos = live_position_size();
            strategy_close("base");
            strategy_entry("turn", !c_.seed_long);
        }
        if (i == 4) {
            after_pos = live_position_size();
            strategy_close_all();
        }
    }

    const Case& c_;
    double before_pos = kNaN;
    double after_pos = kNaN;
};

int run_case(const Case& c) {
    const double sign = c.seed_long ? 1.0 : -1.0;
    std::vector<Bar> bars;
    const int n_chart = 6;
    if (c.magnified) {
        for (int i = 0; i < n_chart * 3; ++i) {
            const double p = 100.0 + (i / 3);
            bars.push_back({p, p + 0.5, p - 0.5, p, 100.0, kStart + i * kSubMs});
        }
    } else {
        for (int i = 0; i < n_chart; ++i) {
            const double p = 100.0 + i;
            bars.push_back({p, p + 0.5, p - 0.5, p, 100.0, kStart + i * kChartMs});
        }
    }
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()),
             c.magnified ? "5" : "15", "15", c.magnified);

    if (!host.last_error().empty() || host.before_pos != 2.0 * sign) {
        std::fprintf(stderr, "NOT COMPARED %s: error='%s' before_pos=%g\n",
                     c.name, host.last_error().c_str(), host.before_pos);
        return 2;
    }

    bool ok = host.after_pos == -sign && host.closed_trade_count() == 3U
        && host.live_position_size() == 0.0;
    if (host.closed_trade_count() == 3U) {
        const Trade t0 = host.get_trade(0);
        const Trade t1 = host.get_trade(1);
        const Trade t2 = host.get_trade(2);
        ok = ok && t0.entry_id == "base" && t0.exit_id == "Close entry(s) order base"
            && t0.qty == 1.0 && t0.exit_bar_index == 4
            && t1.entry_id == "extra" && t1.exit_id == "turn"
            && t1.qty == 1.0 && t1.exit_bar_index == 4
            && t2.entry_id == "turn" && t2.exit_id == "Close position order"
            && t2.is_long == !c.seed_long
            && t2.qty == 1.0 && t2.entry_bar_index == 4 && t2.exit_bar_index == 5;
    }
    std::printf("%s %s: after_pos=%g (expected %g) trades=%zu\n",
                ok ? "PASS" : "FAIL", c.name, host.after_pos, -sign,
                host.closed_trade_count());
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        {"two-longs-magnifier-off", true, false},
        {"two-shorts-magnifier-off", false, false},
        {"two-longs-magnifier-on", true, true},
        {"two-shorts-magnifier-on", false, true},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
