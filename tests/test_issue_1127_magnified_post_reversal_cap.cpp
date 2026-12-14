// Issue #1127 (follow-up to #1058): with the bar magnifier on and pyramiding=2,
// after a reversal closes the old side's lots (whether 1 lot or a full 2-lot
// base) the new side opens up to 2 lots in the same calculation and refuses a
// third entry. A smaller correction can end flat. Changing a pending
// entry's side under its existing ID stops the run at the call.
#include <pineforge/bar.hpp>
#include <pineforge/run_failure.hpp>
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

enum class Mode {
    CloseBaseThenOtherAndThird,
    FullTwoLotBaseThenOther,
    CloseTurnThenOther,
    CloseBaseSameIdReissue,
    OppositeSideReissueS7,
};

struct Case {
    const char* name;
    bool seed_long;
    Mode mode;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& c) : c_(c) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000.0;
        if (c.mode == Mode::OppositeSideReissueS7) {
            cfg.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            cfg.default_qty_value = 60.0;
            cfg.margin_long = 100.0;
            cfg.margin_short = 100.0;
        } else {
            cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
            cfg.default_qty_value = 1.0;
        }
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
        if (c_.mode == Mode::FullTwoLotBaseThenOther) {
            if (i == 0) strategy_entry("base1", c_.seed_long);
            if (i == 1) strategy_entry("base2", c_.seed_long);
        } else if (i == 0) {
            strategy_entry("base", c_.seed_long);
        }
        if (i == 2) {
            before_pos = live_position_size();
            strategy_entry("turn", !c_.seed_long);
            if (c_.mode == Mode::CloseTurnThenOther) {
                strategy_close("turn");
            } else if (c_.mode == Mode::FullTwoLotBaseThenOther) {
                strategy_close("base1");
            } else {
                strategy_close("base");
            }
            if (c_.mode == Mode::CloseBaseSameIdReissue) {
                strategy_entry("turn", !c_.seed_long);
            } else if (c_.mode == Mode::OppositeSideReissueS7) {
                // derived from recorded REX batch 1 (same-id opposite-side re-call of a pending
                // market order, same calculation); the old two-trade value was engine output
                // with no TradingView reading.
                reissue_bar = i;
                strategy_entry("turn", c_.seed_long);
                reissue_returned = true;
            } else {
                strategy_entry("other", !c_.seed_long);
                if (c_.mode == Mode::CloseBaseThenOtherAndThird) {
                    strategy_entry("third", !c_.seed_long);
                }
            }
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
    int reissue_bar = -1;
    bool reissue_returned = false;
};

int run_case(const Case& c) {
    const double sign = c.seed_long ? 1.0 : -1.0;
    const bool s7_case = c.mode == Mode::OppositeSideReissueS7;
    const bool full_two_lot = c.mode == Mode::FullTwoLotBaseThenOther;
    const bool flat_reissue = c.mode == Mode::CloseBaseSameIdReissue;
    std::vector<Bar> bars;
    const int n_chart = 6;
    for (int i = 0; i < n_chart * 3; ++i) {
        const double p = s7_case ? 100.0 : (100.0 + (i / 3));
        bars.push_back({p, p + 0.5, p - 0.5, p, 100.0, kStart + i * kSubMs});
    }
    Host host(c);
    host.run(bars.data(), static_cast<int>(bars.size()), "5", "15", true);

    const double expected_before = s7_case ? (600.0 * sign)
        : (full_two_lot ? (2.0 * sign) : sign);
    if ((!s7_case && !host.last_error().empty()) || host.before_pos != expected_before) {
        std::fprintf(stderr, "NOT COMPARED %s: error='%s' before_pos=%g expected=%g\n",
                     c.name, host.last_error().c_str(), host.before_pos, expected_before);
        return 2;
    }

    if (s7_case) {
        // expectation corrected: two trades -> none, because the second
        // turn call stops the calculation before either order can fill.
        const auto& error = host.last_error();
        const std::string args = run_failure_args_of(host);
        const bool stopped = host.reissue_bar == 2 && !host.reissue_returned
            && host.last_run_status() == 1 && host.native_state().kind == NativeLifecycleKind::Failed
            && error.find("Error on bar 2:") != std::string::npos
            && args.find("\"argument\":\"RE10028\"") != std::string::npos
            && host.pending_after == -1 && host.closed_trade_count() == 0;
        if (!stopped)
            std::fprintf(stderr, "FAIL %s: expected RE10028 on bar 2, no subsequent trades; "
                         "got '%s', args '%s', call bar %d, returned %d, closed trades %zu\n",
                         c.name, error.c_str(), args.c_str(), host.reissue_bar, host.reissue_returned,
                         host.closed_trade_count());
        return stopped ? 0 : 1;
    }

    const double expected_after = flat_reissue ? 0.0 : -2.0 * sign;
    const std::size_t expected_trades = flat_reissue ? 1U : (full_two_lot ? 4U : 3U);
    bool ok = host.after_pos == expected_after && host.pending_after == 0
        && host.closed_trade_count() == expected_trades
        && host.live_position_size() == 0.0;
    std::string base_exit_id;
    if (host.closed_trade_count() == expected_trades) {
        if (full_two_lot) {
            const Trade t0 = host.get_trade(0);
            const Trade t1 = host.get_trade(1);
            const Trade t2 = host.get_trade(2);
            const Trade t3 = host.get_trade(3);
            base_exit_id = t0.exit_id;
            ok = ok && t0.entry_id == "base1" && t0.exit_id == "turn"
                && t0.is_long == c.seed_long && t0.qty == 1.0
                && t0.entry_bar_index == 1 && t0.exit_bar_index == 3
                && t1.entry_id == "base2" && t1.exit_id == "turn"
                && t1.is_long == c.seed_long && t1.qty == 1.0
                && t1.entry_bar_index == 2 && t1.exit_bar_index == 3
                && t2.entry_id == "turn" && t2.exit_id == "__close__"
                && t2.is_long == !c.seed_long && t2.qty == 1.0
                && t2.entry_bar_index == 3 && t2.exit_bar_index == 4
                && t3.entry_id == "other" && t3.exit_id == "__close__"
                && t3.is_long == !c.seed_long && t3.qty == 1.0
                && t3.entry_bar_index == 3 && t3.exit_bar_index == 4;
        } else {
            const Trade t0 = host.get_trade(0);
            base_exit_id = t0.exit_id;
            ok = ok && t0.entry_id == "base" && t0.exit_id == "turn"
                && t0.is_long == c.seed_long && t0.qty == 1.0
                && t0.entry_bar_index == 1 && t0.exit_bar_index == 3;
            if (!flat_reissue) {
                const Trade t1 = host.get_trade(1);
                const Trade t2 = host.get_trade(2);
                ok = ok && t1.entry_id == "turn" && t1.exit_id == "__close__"
                    && t1.is_long == !c.seed_long && t1.qty == 1.0
                    && t1.entry_bar_index == 3 && t1.exit_bar_index == 4
                    && t2.entry_id == "other" && t2.exit_id == "__close__"
                    && t2.is_long == !c.seed_long && t2.qty == 1.0
                    && t2.entry_bar_index == 3 && t2.exit_bar_index == 4;
            }
        }
    }
    std::printf("%s %s: after_pos=%g (expected %g) pending=%d trades=%zu exit_id=%s\n",
                ok ? "PASS" : "FAIL", c.name, host.after_pos, expected_after,
                host.pending_after, host.closed_trade_count(), base_exit_id.c_str());
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Case cases[] = {
        {"long-base-pyr2-third-capped", true, Mode::CloseBaseThenOtherAndThird},
        {"short-base-pyr2-third-capped", false, Mode::CloseBaseThenOtherAndThird},
        {"long-full-2lot-base-pyr2", true, Mode::FullTwoLotBaseThenOther},
        {"short-full-2lot-base-pyr2", false, Mode::FullTwoLotBaseThenOther},
        {"long-base-close-turn-other", true, Mode::CloseTurnThenOther},
        {"short-base-close-turn-other", false, Mode::CloseTurnThenOther},
        {"long-base-same-id-pyr2", true, Mode::CloseBaseSameIdReissue},
        {"short-base-same-id-pyr2", false, Mode::CloseBaseSameIdReissue},
        {"long-base-same-id-opposite-reissue-s7", true, Mode::OppositeSideReissueS7},
        {"short-base-same-id-opposite-reissue-s7", false, Mode::OppositeSideReissueS7},
    };
    int status = 0;
    for (const auto& c : cases) {
        const int rc = run_case(c);
        if (rc > status) status = rc;
    }
    return status;
}
