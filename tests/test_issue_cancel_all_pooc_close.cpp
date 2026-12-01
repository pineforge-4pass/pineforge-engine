// strategy.cancel_all() after strategy.close("Old") on the same bar under
// process_orders_on_close = true, mirrored long and short, plus a
// process_orders_on_close = false control pinning main's known behaviour (#1057).
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1794787200000LL;
constexpr std::int64_t kChartMs = 900000LL;

// TradingView reading (process_orders_on_close = true, entry, then on the next
// bar strategy.close(id) followed by strategy.cancel_all()): the position is
// unchanged on the following bar (+1 long, -1 short) and no close trade is
// recorded, so cancel_all() withdraws the queued close, as it does without
// process_orders_on_close.
constexpr bool kPoocReadingCited = true;

struct Case {
    const char* name;
    bool process_orders_on_close;
    bool is_long;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 1;
        cfg.margin_long = 100.0;
        cfg.margin_short = 100.0;
        cfg.process_orders_on_close = c.process_orders_on_close;
        cfg.calc_on_order_fills = false;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        configure_pine_strategy(cfg);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("Old", c_.is_long);
        if (i == 1) {
            before_pos = live_position_size();
            strategy_close("Old");
            strategy_cancel_all();
        }
        if (i == 2) {
            after_pos = live_position_size();
            trades_at_bar2 = closed_trade_count();
        }
    }

    const Case& c_;
    double before_pos = kNaN;
    double after_pos = kNaN;
    std::size_t trades_at_bar2 = 0U;
};

int run_case(const Case& c) {
    const double sign = c.is_long ? 1.0 : -1.0;
    std::vector<Bar> bars;
    for (int i = 0; i < 4; ++i) {
        const double p = 100.0 + i;
        bars.push_back({p, p + 0.5, p - 0.5, p, 100.0, kStart + i * kChartMs});
    }
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    if (!host.last_error().empty() || host.before_pos != sign
        || std::isnan(host.after_pos)) {
        std::fprintf(stderr,
                     "NOT COMPARED %s: error='%s' before_pos=%g after_pos=%g\n",
                     c.name, host.last_error().c_str(), host.before_pos,
                     host.after_pos);
        return 2;
    }

    if constexpr (!kPoocReadingCited) {
        if (c.process_orders_on_close) {
            std::printf("NOT COMPARED %s: no TradingView reading for this case\n",
                        c.name);
            return 77;
        }
    }

    const bool ok = host.after_pos == sign
        && host.trades_at_bar2 == 0U
        && host.closed_trade_count() == 0U
        && host.live_position_size() == sign;
    std::printf("%s %s: after_pos=%g (expected %g) trades_bar2=%zu trades_end=%zu (expected 0)\n",
                ok ? "PASS" : "FAIL", c.name, host.after_pos, sign,
                host.trades_at_bar2, host.closed_trade_count());
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        {"pooc-long", true, true},
        {"pooc-short", true, false},
        {"non-pooc-control-long", false, true},
        {"non-pooc-control-short", false, false},
    };
    int fail_status = 0;
    bool has_not_compared = false;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc == 77) {
            has_not_compared = true;
        } else if (rc > fail_status) {
            fail_status = rc;
        }
    }
    if (fail_status != 0) return fail_status;
    return has_not_compared ? 77 : 0;
}
