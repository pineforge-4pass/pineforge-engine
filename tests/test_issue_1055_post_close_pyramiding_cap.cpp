// Issue #1055: same-side market entries queued behind a flattening named close
// remain subject to the pyramiding cap at both placement and release.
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
constexpr std::int64_t kChartMs = 900000LL;

enum class Mode {
    SameSideAfterClose,
    OppositeSideAfterClose,
    EntriesBeforeCloseAll,
};

struct Case {
    const char* name;
    bool is_long;
    bool magnified;
    int pyramiding;
    bool cancel_first;
    Mode mode;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = c.pyramiding;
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
        if (i == 0) strategy_entry("base", c_.is_long);
        if (i == 2) {
            before_pos = live_position_size();
            if (c_.mode == Mode::EntriesBeforeCloseAll) {
                strategy_entry("a", !c_.is_long);
                strategy_entry("b", !c_.is_long);
                strategy_close_all();
            } else {
                const bool entry_side =
                    c_.mode == Mode::OppositeSideAfterClose ? !c_.is_long : c_.is_long;
                strategy_close("base");
                strategy_entry("a1", entry_side);
                if (c_.cancel_first) strategy_cancel("a1");
                strategy_entry("a2", entry_side);
                if (c_.pyramiding >= 2) strategy_entry("a3", entry_side);
            }
        }
        if (i == 3) {
            after_pos = live_position_size();
            strategy_close_all();
        }
    }

    const Case& c_;
    double before_pos = kNaN;
    double after_pos = kNaN;
};

int run_case(const Case& c) {
    const double sign = c.is_long ? 1.0 : -1.0;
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

    if (!host.last_error().empty() || host.before_pos != sign) {
        std::fprintf(stderr, "NOT COMPARED %s: error='%s' before_pos=%g\n",
                     c.name, host.last_error().c_str(), host.before_pos);
        return 2;
    }

    const bool opens_opposite = c.mode != Mode::SameSideAfterClose;
    const bool open_is_long = opens_opposite ? !c.is_long : c.is_long;
    const double open_sign = open_is_long ? 1.0 : -1.0;
    const int expected_lots =
        c.mode == Mode::EntriesBeforeCloseAll ? 2 : (c.pyramiding >= 2 ? 2 : 1);
    const double expected_after = open_sign * static_cast<double>(expected_lots);
    const std::size_t expected_trades = static_cast<std::size_t>(expected_lots + 1);
    bool ok = host.after_pos == expected_after
        && host.closed_trade_count() == expected_trades
        && host.live_position_size() == 0.0;
    if (host.closed_trade_count() == expected_trades) {
        const Trade t0 = host.get_trade(0);
        const std::string base_exit =
            c.mode == Mode::EntriesBeforeCloseAll ? "__close__" : "__close__base";
        ok = ok && t0.entry_id == "base" && t0.exit_id == base_exit
            && t0.is_long == c.is_long && t0.qty == 1.0
            && t0.entry_bar_index == 1 && t0.exit_bar_index == 3;
        const Trade t1 = host.get_trade(1);
        const std::string first_open = c.mode == Mode::EntriesBeforeCloseAll
            ? "a" : (c.cancel_first ? "a2" : "a1");
        ok = ok && t1.entry_id == first_open && t1.exit_id == "__close__"
            && t1.is_long == open_is_long && t1.qty == 1.0
            && t1.entry_bar_index == 3 && t1.exit_bar_index == 4;
        if (expected_lots == 2) {
            const Trade t2 = host.get_trade(2);
            const std::string second_open =
                c.mode == Mode::EntriesBeforeCloseAll ? "b" : "a2";
            ok = ok && t2.entry_id == second_open && t2.exit_id == "__close__"
                && t2.is_long == open_is_long && t2.qty == 1.0
                && t2.entry_bar_index == 3 && t2.exit_bar_index == 4;
        }
    }
    std::printf("%s %s: after_pos=%g (expected %g) trades=%zu\n",
                ok ? "PASS" : "FAIL", c.name, host.after_pos, expected_after,
                host.closed_trade_count());
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        {"long-pyr1-magnifier-off", true, false, 1, false, Mode::SameSideAfterClose},
        {"short-pyr1-magnifier-off", false, false, 1, false, Mode::SameSideAfterClose},
        {"long-pyr1-magnifier-on", true, true, 1, false, Mode::SameSideAfterClose},
        {"short-pyr1-magnifier-on", false, true, 1, false, Mode::SameSideAfterClose},
        {"long-pyr1-cancel-a1-control", true, false, 1, true, Mode::SameSideAfterClose},
        {"long-pyr2-third-capped", true, false, 2, false, Mode::SameSideAfterClose},
        {"short-close-then-two-long-capped", false, false, 1, false, Mode::OppositeSideAfterClose},
        {"long-close-then-two-short-capped", true, false, 1, false, Mode::OppositeSideAfterClose},
        {"short-two-long-then-close-all", false, false, 1, false, Mode::EntriesBeforeCloseAll},
        {"long-two-short-then-close-all", true, false, 1, false, Mode::EntriesBeforeCloseAll},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
