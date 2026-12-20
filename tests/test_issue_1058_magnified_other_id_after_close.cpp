// Issue #1058: with the bar magnifier on and pyramiding=2, skipping a close
// paired to an earlier reversal entry applies only to a same-id reissue of
// that reversal, not to a later opposite entry with a different id (both open: TradingView's reading in #1127).
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1794787200000LL;
constexpr std::int64_t kSubMs = 300000LL;

struct Case {
    const char* name;
    bool seed_long;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 2;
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
        if (i == 2) {
            before_pos = live_position_size();
            strategy_entry("turn", !c_.seed_long);
            strategy_close("base");
            strategy_entry("other", !c_.seed_long);
        }
        if (i == 3) {
            after_pos = live_position_size();
            pending_after = pending_order_count();
            strategy_close_all();
        }
    }

    const Case& c_;
    double before_pos = kNaN;
    double after_pos = kNaN;
    int pending_after = -1;
};

int run_case(const Case& c) {
    const double sign = c.seed_long ? 1.0 : -1.0;
    std::vector<Bar> bars;
    const int n_chart = 6;
    for (int i = 0; i < n_chart * 3; ++i) {
        const double p = 100.0 + (i / 3);
        bars.push_back({p, p + 0.5, p - 0.5, p, 100.0, kStart + i * kSubMs});
    }
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "5", "15", true);

    if (!host.last_error().empty() || host.before_pos != sign) {
        std::fprintf(stderr, "NOT COMPARED %s: error='%s' before_pos=%g\n",
                     c.name, host.last_error().c_str(), host.before_pos);
        return 2;
    }

    const double expected_after = -2.0 * sign;  // expectation corrected (#1127): -1 -> -2, 2 -> 3 trades
    bool ok = host.after_pos == expected_after && host.pending_after == 0
        && host.closed_trade_count() == 3U && host.live_position_size() == 0.0;
    std::string base_exit_id;
    if (host.closed_trade_count() == 3U) {
        const Trade t0 = host.get_trade(0);
        const Trade t1 = host.get_trade(1);
        const Trade t2 = host.get_trade(2);
        base_exit_id = t0.exit_id;
        ok = ok && t0.entry_id == "base" && t0.exit_id == "turn"
            && t0.is_long == c.seed_long && t0.qty == 1.0
            && t0.entry_bar_index == 1 && t0.exit_bar_index == 3
            && t1.entry_id == "turn" && t1.exit_id == "Close position order"
            && t1.is_long == !c.seed_long && t1.qty == 1.0
            && t1.entry_bar_index == 3 && t1.exit_bar_index == 4
            && t2.entry_id == "other" && t2.exit_id == "Close position order"
            && t2.is_long == !c.seed_long && t2.qty == 1.0
            && t2.entry_bar_index == 3 && t2.exit_bar_index == 4;
    }
    std::printf("%s %s: after_pos=%g (expected %g) pending=%d trades=%zu exit_id=%s\n",
                ok ? "PASS" : "FAIL", c.name, host.after_pos, expected_after,
                host.pending_after, host.closed_trade_count(), base_exit_id.c_str());
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        {"long-base-magnifier-on", true},
        {"short-base-magnifier-on", false},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
