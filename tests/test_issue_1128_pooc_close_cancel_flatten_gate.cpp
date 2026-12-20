// Issue #1128 (N1): under process_orders_on_close with pyramiding=0, an
// intervening strategy.cancel() of an unrelated id between strategy.close()
// and a same-side strategy.entry() must still treat the queued POOC close
// batch as flattening the position so the re-entry is admitted.
// strategy.cancel_all() still withdraws the POOC close batch and leaves the
// same-side re-entry blocked at pyramiding=0.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1794787200000LL;
constexpr std::int64_t kChartMs = 900000LL;

struct Case {
    const char* name;
    bool seed_long;
    bool intervening_cancel;
    bool use_cancel_all;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 1000000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.pyramiding = 0;
        cfg.margin_long = 100.0;
        cfg.margin_short = 100.0;
        cfg.process_orders_on_close = true;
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
        if (i == 0) strategy_entry("base", c_.seed_long);
        if (i == 2) {
            before_pos = live_position_size();
            strategy_close("base");
            if (c_.use_cancel_all) strategy_cancel_all();
            else if (c_.intervening_cancel) strategy_cancel("unused");
            strategy_entry("reopen", c_.seed_long);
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
    const double sign = c.seed_long ? 1.0 : -1.0;
    std::vector<Bar> bars;
    for (int i = 0; i < 6; ++i) {
        const double p = 100.0 + i;
        bars.push_back({p, p + 0.5, p - 0.5, p, 100.0, kStart + i * kChartMs});
    }
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);

    if (!host.last_error().empty() || host.before_pos != sign) {
        std::printf("NOT COMPARED %s error='%s' before_pos=%g expected=%g\n",
                    c.name, host.last_error().c_str(), host.before_pos, sign);
        return 2;
    }

    std::printf("%s\n", c.name);
    bool ok = true;
    auto check_double = [&](const char* what, double expected, double actual) {
        if (actual != expected) {
            std::printf("  FAIL %s %s expected=%g actual=%g\n",
                        c.name, what, expected, actual);
            ok = false;
        }
    };
    auto check_size = [&](const char* what, std::size_t expected, std::size_t actual) {
        if (actual != expected) {
            std::printf("  FAIL %s %s expected=%zu actual=%zu\n",
                        c.name, what, expected, actual);
            ok = false;
        }
    };
    auto check_str = [&](const char* what, const char* expected, const std::string& actual) {
        if (actual != expected) {
            std::printf("  FAIL %s %s expected=%s actual=%s\n",
                        c.name, what, expected, actual.c_str());
            ok = false;
        }
    };
    auto check_bool = [&](const char* what, bool expected, bool actual) {
        if (actual != expected) {
            std::printf("  FAIL %s %s expected=%d actual=%d\n",
                        c.name, what, expected ? 1 : 0, actual ? 1 : 0);
            ok = false;
        }
    };
    auto check_int = [&](const char* what, int expected, int actual) {
        if (actual != expected) {
            std::printf("  FAIL %s %s expected=%d actual=%d\n",
                        c.name, what, expected, actual);
            ok = false;
        }
    };

    check_double("after_pos", sign, host.after_pos);
    check_double("final_pos", 0.0, host.live_position_size());
    if (!c.use_cancel_all) {
        check_size("closed_trade_count", 2U, host.closed_trade_count());
        if (host.closed_trade_count() == 2U) {
            const Trade t0 = host.get_trade(0);
            const Trade t1 = host.get_trade(1);
            check_str("t0.entry_id", "base", t0.entry_id);
            // strategy.close("base") closed the seed.
            check_str("t0.exit_id", "Close entry(s) order base", t0.exit_id);
            check_bool("t0.is_long", c.seed_long, t0.is_long);
            check_double("t0.qty", 1.0, t0.qty);
            check_int("t0.entry_bar_index", 0, t0.entry_bar_index);
            check_int("t0.exit_bar_index", 2, t0.exit_bar_index);
            check_str("t1.entry_id", "reopen", t1.entry_id);
            // strategy.close_all closed the reopened lot.
            check_str("t1.exit_id", "Close position order", t1.exit_id);
            check_bool("t1.is_long", c.seed_long, t1.is_long);
            check_double("t1.qty", 1.0, t1.qty);
            check_int("t1.entry_bar_index", 2, t1.entry_bar_index);
            check_int("t1.exit_bar_index", 3, t1.exit_bar_index);
        }
    } else {
        check_size("closed_trade_count", 1U, host.closed_trade_count());
        if (host.closed_trade_count() == 1U) {
            const Trade t0 = host.get_trade(0);
            check_str("t0.entry_id", "base", t0.entry_id);
            // strategy.close_all closed the seed.
            check_str("t0.exit_id", "Close position order", t0.exit_id);
            check_bool("t0.is_long", c.seed_long, t0.is_long);
            check_double("t0.qty", 1.0, t0.qty);
            check_int("t0.entry_bar_index", 0, t0.entry_bar_index);
            check_int("t0.exit_bar_index", 3, t0.exit_bar_index);
        }
    }
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        {"long-pooc-close-cancel-reopen", true, true, false},
        {"short-pooc-close-cancel-reopen", false, true, false},
        {"long-pooc-close-no-cancel-reopen", true, false, false},
        {"short-pooc-close-no-cancel-reopen", false, false, false},
        {"long-pooc-close-cancel-all-reopen", true, false, true},
        {"short-pooc-close-cancel-all-reopen", false, false, true},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
