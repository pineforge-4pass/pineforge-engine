// Issue #1047 (fixed by #964, pinned here): a strategy.exit placed with a
// reversal strategy.entry keeps working and exits the reversed lot before a
// later close_all, even when that entry id previously traded and closed on the
// opposite side, in both directions, matching TradingView.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kD0 = 1794787200000LL; // 2026-11-16 00:00 UTC
constexpr std::int64_t kMinMs = 60000LL;
constexpr std::int64_t kBarMs = 15LL * kMinMs;
constexpr std::int64_t kStart = kD0 + 780LL * kMinMs;

bool near(double a, double b) { return std::fabs(a - b) <= 1e-6; }

struct Case {
    const char* name;
    bool reverse_into_long;
    bool reuse_entry_id;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 1000000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 2;
        cfg.margin_long = 100.0;
        cfg.margin_short = 100.0;
        cfg.process_orders_on_close = false;
        cfg.calc_on_order_fills = false;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
    }

    void on_source_bar(const Bar& b) override {
        const std::int64_t t = b.timestamp;
        const char* prior_id = c_.reuse_entry_id ? "rv" : "prior";
        if (t == kD0 + 780LL * kMinMs) {
            strategy_entry(prior_id, !c_.reverse_into_long);
        }
        if (t == kD0 + 810LL * kMinMs) {
            prior_pos = live_position_size();
            strategy_close(prior_id, "rv-off");
        }
        if (t == kD0 + 840LL * kMinMs) {
            flat_pos = live_position_size();
            strategy_entry("base5", !c_.reverse_into_long);
        }
        if (t == kD0 + 885LL * kMinMs) {
            base_pos = live_position_size();
            strategy_entry("rv", c_.reverse_into_long);
            strategy_exit("xr5", "rv", kNaN, kNaN, kNaN, kNaN, kNaN, 100.0,
                          "", kNaN, "", 20.0, 20.0);
        }
        if (t == kD0 + 900LL * kMinMs) {
            rev_pos = live_position_size();
        }
        if (t == kD0 + 915LL * kMinMs) {
            before_close_all_pos = live_position_size();
            strategy_close_all();
        }
    }

    const Case& c_;
    double prior_pos = kNaN;
    double flat_pos = kNaN;
    double base_pos = kNaN;
    double rev_pos = kNaN;
    double before_close_all_pos = kNaN;
};

int run_case(const Case& c) {
    const double sign = c.reverse_into_long ? 1.0 : -1.0;
    const char* prior_id = c.reuse_entry_id ? "rv" : "prior";
    std::vector<Bar> bars;
    bars.reserve(12);
    for (int i = 0; i < 12; ++i) {
        // Bar 9 (d0 + 915m) crosses xr5's 20-tick (0.20) profit level before
        // on_source_bar runs strategy.close_all(); bar 8 stays inside the
        // bracket so rev_pos confirms the reversal fill first.
        double h = 100.05;
        double l = 99.95;
        if (i == 9) {
            if (c.reverse_into_long) {
                h = 101.0;
            } else {
                l = 99.0;
            }
        }
        bars.push_back({100.0, h, l, 100.0, 1000.0, kStart + i * kBarMs});
    }
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    const bool setup_ok = host.last_error().empty()
        && host.prior_pos == -sign
        && host.flat_pos == 0.0
        && host.base_pos == -sign
        && host.rev_pos == sign;
    if (!setup_ok) {
        std::fprintf(stderr,
                     "NOT COMPARED %s: error='%s' prior=%g flat=%g base=%g rev=%g\n",
                     c.name, host.last_error().c_str(), host.prior_pos, host.flat_pos,
                     host.base_pos, host.rev_pos);
        return 2;
    }

    const double expected_exit_price = 100.0 + sign * 0.20;
    bool ok = host.before_close_all_pos == 0.0
        && host.live_position_size() == 0.0
        && host.closed_trade_count() == 3U;
    std::string actual_exit;
    int actual_exit_bar = -1;
    double actual_exit_price = kNaN;
    if (host.closed_trade_count() == 3U) {
        const Trade t0 = host.get_trade(0);
        const Trade t1 = host.get_trade(1);
        const Trade t2 = host.get_trade(2);
        actual_exit = t2.exit_id;
        actual_exit_bar = t2.exit_bar_index;
        actual_exit_price = t2.exit_price;
        ok = ok && t0.entry_id == prior_id
            && t0.exit_id == std::string("Close entry(s) order ") + prior_id
            && t0.is_long == !c.reverse_into_long && t0.qty == 1.0
            && t0.entry_bar_index == 1 && t0.exit_bar_index == 3
            && t1.entry_id == "base5" && t1.exit_id == "rv"
            && t1.is_long == !c.reverse_into_long && t1.qty == 1.0
            && t1.entry_bar_index == 5 && t1.exit_bar_index == 8
            && t2.entry_id == "rv" && t2.exit_id == "xr5"
            && t2.exit_from_bracket
            && t2.is_long == c.reverse_into_long && t2.qty == 1.0
            && t2.entry_bar_index == 8 && t2.exit_bar_index == 9
            && near(t2.exit_price, expected_exit_price);
    }
    std::printf("%s %s: trades=%zu rv_exit='%s'@bar%d price=%.2f before_close_all=%g\n",
                ok ? "PASS" : "FAIL", c.name, host.closed_trade_count(),
                actual_exit.c_str(), actual_exit_bar, actual_exit_price,
                host.before_close_all_pos);
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        {"reverse-into-long-reused-id", true, true},
        {"reverse-into-short-reused-id", false, true},
        {"reverse-into-long-fresh-id-control", true, false},
        {"reverse-into-short-fresh-id-control", false, false},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
