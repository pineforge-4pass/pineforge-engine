// Issue #1055: same-side market entries after a flattening named close
// respect pyramiding with the bar magnifier off or on. At pyramiding 1,
// only the first opposite-side entry fills when placed with a named close
// or close_all. The base exits via the first entry if close_all comes last.
// A cancel sets the projected position back to the open lots, so an entry
// called after it meets a full book again and places nothing.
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
constexpr std::int64_t kStart = 1794787200000LL;
constexpr std::int64_t kSubMs = 300000LL;
constexpr std::int64_t kChartMs = 900000LL;

enum class Mode {
    SameSideAfterClose,
    TwoLotBaseSameSideAfterClose,
    OppositeSideAfterClose,
    EntriesBeforeCloseAll,
    EntriesAfterCloseAll,
    SameSideAfterCloseAll,
};

struct Case {
    const char* name;
    bool is_long;
    bool magnified;
    int pyramiding;
    bool cancel_first;
    bool explicit_qty;
    Mode mode;
    bool on_close = false;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = c.pyramiding;
        cfg.process_orders_on_close = c.on_close;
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
        const double q = c_.explicit_qty ? 1.0 : kNaN;
        if (c_.mode == Mode::TwoLotBaseSameSideAfterClose) {
            if (i == 0) strategy_entry("base1", c_.is_long, kNaN, kNaN, q);
            if (i == 1) strategy_entry("base2", c_.is_long, kNaN, kNaN, q);
        } else if (i == 0) {
            strategy_entry("base", c_.is_long, kNaN, kNaN, q);
        }
        if (i == 2) {
            before_pos = live_position_size();
            if (c_.mode == Mode::EntriesBeforeCloseAll) {
                strategy_entry("a", !c_.is_long, kNaN, kNaN, q);
                strategy_entry("b", !c_.is_long, kNaN, kNaN, q);
                strategy_close_all();
            } else if (c_.mode == Mode::EntriesAfterCloseAll) {
                strategy_close_all();
                strategy_entry("a1", !c_.is_long, kNaN, kNaN, q);
                strategy_entry("a2", !c_.is_long, kNaN, kNaN, q);
            } else if (c_.mode == Mode::SameSideAfterCloseAll) {
                strategy_close_all();
                strategy_entry("a1", c_.is_long, kNaN, kNaN, q);
                strategy_entry("a2", c_.is_long, kNaN, kNaN, q);
            } else {
                const bool entry_side =
                    c_.mode == Mode::OppositeSideAfterClose ? !c_.is_long : c_.is_long;
                if (c_.mode == Mode::TwoLotBaseSameSideAfterClose) {
                    strategy_close("base1", "", kNaN, kNaN, false, 1);
                    strategy_close("base2", "", kNaN, kNaN, false, 2);
                } else {
                    strategy_close("base");
                }
                strategy_entry("a1", entry_side, kNaN, kNaN, q);
                if (c_.cancel_first) strategy_cancel("a1");
                strategy_entry("a2", entry_side, kNaN, kNaN, q);
                if (c_.pyramiding >= 2) strategy_entry("a3", entry_side, kNaN, kNaN, q);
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
    const bool two_lot_base = c.mode == Mode::TwoLotBaseSameSideAfterClose;
    const bool close_all_mode =
        c.mode == Mode::EntriesBeforeCloseAll || c.mode == Mode::EntriesAfterCloseAll
        || c.mode == Mode::SameSideAfterCloseAll;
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

    const double expected_before = two_lot_base ? (2.0 * sign) : sign;
    const bool opens_opposite =
        c.mode != Mode::SameSideAfterCloseAll
        && (c.mode == Mode::OppositeSideAfterClose || close_all_mode);
    const bool open_is_long = opens_opposite ? !c.is_long : c.is_long;
    const double open_sign = open_is_long ? 1.0 : -1.0;
    // With a cancel: recorded on TradingView, on both sides. The cancel puts the
    // closed units back into what the script plans with, so the next entry is
    // refused, after a strategy.close as after a close_all. The close still fills.
    const int expected_lots = c.cancel_first ? 0 : c.pyramiding >= 2 ? 2 : 1;
    const double expected_after = open_sign * static_cast<double>(expected_lots);
    const std::size_t base_trades = two_lot_base ? 2U : 1U;
    const std::size_t expected_trades = base_trades + static_cast<std::size_t>(expected_lots);
    if (!host.last_error().empty() || host.before_pos != expected_before
        || std::isnan(host.after_pos)) {
        std::fprintf(stderr, "NOT COMPARED %s: error='%s' before_pos=%g (expected %g) "
                             "after_pos=%g (expected %g)\n",
                     c.name, host.last_error().c_str(), host.before_pos, expected_before,
                     host.after_pos, expected_after);
        return 2;
    }
    bool ok = host.after_pos == expected_after
        && host.closed_trade_count() == expected_trades
        && host.live_position_size() == 0.0;
    if (host.closed_trade_count() == expected_trades) {
        if (two_lot_base) {
            const Trade t0 = host.get_trade(0);
            const Trade t1 = host.get_trade(1);
            const Trade t2 = host.get_trade(2);
            const Trade t3 = host.get_trade(3);
            ok = ok && t0.entry_id == "base1" && t0.exit_id == "__close__base1"
                && t0.is_long == c.is_long && t0.qty == 1.0
                && t0.entry_bar_index == 1 && t0.exit_bar_index == 3
                && t1.entry_id == "base2" && t1.exit_id == "__close__base2"
                && t1.is_long == c.is_long && t1.qty == 1.0
                && t1.entry_bar_index == 2 && t1.exit_bar_index == 3
                && t2.entry_id == "a1" && t2.exit_id == "__close__"
                && t2.is_long == open_is_long && t2.qty == 1.0
                && t2.entry_bar_index == 3 && t2.exit_bar_index == 4
                && t3.entry_id == "a2" && t3.exit_id == "__close__"
                && t3.is_long == open_is_long && t3.qty == 1.0
                && t3.entry_bar_index == 3 && t3.exit_bar_index == 4;
        } else {
            const int delay = c.on_close ? 0 : 1;
            const Trade t0 = host.get_trade(0);
            // expectation corrected (#1055, TradingView reading)
            const std::string base_exit = c.mode == Mode::EntriesBeforeCloseAll
                ? "a" : (close_all_mode ? "__close__" : "__close__base");
            ok = ok && t0.entry_id == "base" && t0.exit_id == base_exit
                && t0.is_long == c.is_long && t0.qty == 1.0
                && t0.entry_bar_index == delay && t0.exit_bar_index == 2 + delay;
            if (expected_lots >= 1) {
                const Trade t1 = host.get_trade(1);
                const std::string first_open =
                    c.mode == Mode::EntriesBeforeCloseAll ? "a" : "a1";
                ok = ok && t1.entry_id == first_open && t1.exit_id == "__close__"
                    && t1.is_long == open_is_long && t1.qty == 1.0
                    && t1.entry_bar_index == 2 + delay
                    && t1.exit_bar_index == 3 + delay;
            }
            if (expected_lots == 2) {
                const Trade t2 = host.get_trade(2);
                const std::string second_open =
                    c.mode == Mode::EntriesBeforeCloseAll ? "b" : "a2";
                ok = ok && t2.entry_id == second_open && t2.exit_id == "__close__"
                    && t2.is_long == open_is_long && t2.qty == 1.0
                    && t2.entry_bar_index == 3 && t2.exit_bar_index == 4;
            }
        }
    }
    std::printf("%s %s: after_pos=%g (expected %g) trades=%zu (expected %zu)\n",
                ok ? "PASS" : "FAIL", c.name, host.after_pos, expected_after,
                host.closed_trade_count(), expected_trades);
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        {"long-pyr1-magnifier-off", true, false, 1, false, false, Mode::SameSideAfterClose},
        {"short-pyr1-magnifier-off", false, false, 1, false, false, Mode::SameSideAfterClose},
        {"long-pyr1-magnifier-on", true, true, 1, false, false, Mode::SameSideAfterClose},
        {"short-pyr1-magnifier-on", false, true, 1, false, false, Mode::SameSideAfterClose},
        {"long-pyr1-cancel-a1-control", true, false, 1, true, false, Mode::SameSideAfterClose},
        {"short-pyr1-cancel-a1-control", false, false, 1, true, false, Mode::SameSideAfterClose},
        {"long-pyr2-third-capped-mag-off", true, false, 2, false, false, Mode::SameSideAfterClose},
        {"short-pyr2-third-capped-mag-off", false, false, 2, false, false, Mode::SameSideAfterClose},
        {"long-pyr2-third-capped-mag-on", true, true, 2, false, false, Mode::SameSideAfterClose},
        {"short-pyr2-third-capped-mag-on", false, true, 2, false, false, Mode::SameSideAfterClose},
        {"long-pyr2-explicit-qty-mag-off", true, false, 2, false, true, Mode::SameSideAfterClose},
        {"short-pyr2-explicit-qty-mag-off", false, false, 2, false, true, Mode::SameSideAfterClose},
        {"long-pyr2-explicit-qty-mag-on", true, true, 2, false, true, Mode::SameSideAfterClose},
        {"short-pyr2-explicit-qty-mag-on", false, true, 2, false, true, Mode::SameSideAfterClose},
        {"long-pyr2-full-2lot-base-mag-off", true, false, 2, false, false, Mode::TwoLotBaseSameSideAfterClose},
        {"short-pyr2-full-2lot-base-mag-off", false, false, 2, false, false, Mode::TwoLotBaseSameSideAfterClose},
        {"long-pyr2-full-2lot-base-mag-on", true, true, 2, false, false, Mode::TwoLotBaseSameSideAfterClose},
        {"short-pyr2-full-2lot-base-mag-on", false, true, 2, false, false, Mode::TwoLotBaseSameSideAfterClose},
        // Recorded on TradingView: with orders on the close and one entry
        // allowed, an entry on the held side called after close_all trades at that
        // close. That the second one is refused, and the same calls with fills at
        // the next open, are derived, not measured.
        {"long-close-all-then-long-on-close", true, false, 0, false, false, Mode::SameSideAfterCloseAll, true},
        {"short-close-all-then-short-on-close", false, false, 0, false, false, Mode::SameSideAfterCloseAll, true},
        {"long-close-all-then-long-next-open", true, false, 0, false, false, Mode::SameSideAfterCloseAll},
        {"short-close-all-then-short-next-open", false, false, 0, false, false, Mode::SameSideAfterCloseAll},
        {"short-close-then-two-long-capped-mag-off", false, false, 1, false, false, Mode::OppositeSideAfterClose},
        {"long-close-then-two-short-capped-mag-off", true, false, 1, false, false, Mode::OppositeSideAfterClose},
        // expectation corrected (#1055, TradingView reading)
        // Short base enters bar 1 at 101 and exits via __close__base at bar 3: 101 - 103 = -2.
        // Long a1 enters bar 3 at 103 and exits via __close__ at bar 4: 104 - 103 = +1.
        // Position +1 at bar 3; two trades by bar 4; a2 never fills.
        {"short-close-then-two-long-mag-on-main-release-control", false, true, 1, false, false, Mode::OppositeSideAfterClose},
        // expectation corrected (#1055, TradingView reading)
        // Long base enters bar 1 at 101 and exits via __close__base at bar 3: 103 - 101 = +2.
        // Short a1 enters bar 3 at 103 and exits via __close__ at bar 4: 103 - 104 = -1.
        // Position -1 at bar 3; two trades by bar 4; a2 never fills.
        {"long-close-then-two-short-mag-on-main-release-control", true, true, 1, false, false, Mode::OppositeSideAfterClose},
        // expectation corrected (#1055, TradingView reading)
        // Short base enters bar 1 at 101 and exits via a at bar 3: 101 - 103 = -2.
        // Long a enters bar 3 at 103 and exits via __close__ at bar 4: 104 - 103 = +1.
        // Position +1 at bar 3; two trades by bar 4; b never fills.
        {"short-two-long-before-close-all-main-release-control", false, false, 1, false, false, Mode::EntriesBeforeCloseAll},
        // expectation corrected (#1055, TradingView reading)
        // Long base enters bar 1 at 101 and exits via a at bar 3: 103 - 101 = +2.
        // Short a enters bar 3 at 103 and exits via __close__ at bar 4: 103 - 104 = -1.
        // Position -1 at bar 3; two trades by bar 4; b never fills.
        {"long-two-short-before-close-all-main-release-control", true, false, 1, false, false, Mode::EntriesBeforeCloseAll},
        // expectation corrected (#1055, TradingView reading)
        // Short base enters bar 1 at 101 and exits via __close__ at bar 3: 101 - 103 = -2.
        // Long a1 enters bar 3 at 103 and exits via __close__ at bar 4: 104 - 103 = +1.
        // Position +1 at bar 3; two trades by bar 4; a2 never fills.
        {"short-close-all-then-two-long-main-release-control", false, false, 1, false, false, Mode::EntriesAfterCloseAll},
        // expectation corrected (#1055, TradingView reading)
        // Long base enters bar 1 at 101 and exits via __close__ at bar 3: 103 - 101 = +2.
        // Short a1 enters bar 3 at 103 and exits via __close__ at bar 4: 103 - 104 = -1.
        // Position -1 at bar 3; two trades by bar 4; a2 never fills.
        {"long-close-all-then-two-short-main-release-control", true, false, 1, false, false, Mode::EntriesAfterCloseAll},
    };
    int status = 0;
    int compared = 0;
    int not_compared = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc == 2) {
            ++not_compared;
        } else {
            ++compared;
        }
        if (rc > status) status = rc;
    }
    std::printf("compared %d, not compared %d\n", compared, not_compared);
    if (compared == 0) return 1;
    return status;
}
