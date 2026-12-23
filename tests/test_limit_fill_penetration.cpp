/*
 * test_limit_fill_penetration.cpp — limit fill penetration (N ticks).
 *
 * Covers all 36 measured cells (N in {0, 1, 3}, buy/sell, k in {0, 1, 2, 3, 4, 6}
 * ticks beyond the limit on mintick = 0.01), historical limit order paths,
 * and the direct native penetration option.
 *
 * NDEBUG-PROOF: every assertion uses the returning CHECK macro.
 */

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>
#include <unistd.h>

#include <pineforge/bar.hpp>
#include <pineforge/engine.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/native_run_spec.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#ifdef PINEFORGE_HAS_LIMIT_FILL_PENETRATION_V1
#include <pineforge/detail/scratch_store.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/exit_payload_readback.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include "../src/native_journal_codec.hpp"
#include "../src/source/exit_scratch_versions_production.hpp"

namespace pineforge::source::detail {
pineforge::detail::ScratchStatus freeze_request(
    ExitScratchContext& context, std::uint64_t scope,
    const native_order::Request& value, pineforge::detail::ScratchHandle& version);
pineforge::detail::ScratchKeyOrder exit_payload_key_order() noexcept;
}  // namespace pineforge::source::detail
#endif

using namespace pineforge;

namespace {

int g_pass = 0;
int g_fail = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #cond);\
            ++g_fail;                                                          \
        } else {                                                               \
            ++g_pass;                                                          \
        }                                                                      \
    } while (0)

bool near(double a, double b, double tol = 1e-9) {
    return std::fabs(a - b) <= tol;
}

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kTick = 0.01;
constexpr int64_t kBaseMs = 1'700'001'000'000LL;  // divisible by 1m, 2m, 15m, 30m
constexpr int64_t k1m = 60'000LL;
constexpr int64_t k15m = 900'000LL;

Bar mk_bar(int index, double o, double h, double l, double c, int64_t step_ms = k15m) {
    Bar b;
    b.open = o;
    b.high = h;
    b.low = l;
    b.close = c;
    b.volume = 1000.0;
    b.timestamp = kBaseMs + static_cast<int64_t>(index) * step_ms;
    return b;
}

double price_at_offset_ticks(double limit, bool is_buy, int k_ticks) {
    const long long base_ticks = std::llround(limit * 100.0);
    const long long target_ticks = is_buy ? (base_ticks - k_ticks) : (base_ticks + k_ticks);
    return static_cast<double>(target_ticks) / 100.0;
}

struct ReadCell {
    int n_ticks;
    const char* name;
    bool is_buy;
    int k_ticks;
    double limit;
    bool expect_filled;
};

// All 36 measured cells (N = 0, 1, 3; buy and sell; k = 0, 1, 2, 3, 4, 6).
constexpr ReadCell kCells[] = {
    // N = 0 (12 cells: all fill at exact limit)
    {0, "b0", true,  0, 2321.31, true},
    {0, "b1", true,  1, 2312.59, true},
    {0, "b2", true,  2, 2361.53, true},
    {0, "b3", true,  3, 2357.29, true},
    {0, "b4", true,  4, 2382.18, true},
    {0, "b6", true,  6, 2384.86, true},
    {0, "s0", false, 0, 2358.00, true},
    {0, "s1", false, 1, 2396.41, true},
    {0, "s2", false, 2, 2394.08, true},
    {0, "s3", false, 3, 2393.25, true},
    {0, "s4", false, 4, 2390.77, true},
    {0, "s6", false, 6, 2391.94, true},
    // N = 1 (12 cells: k=0 no fill; k>=1 fill at exact limit)
    {1, "b0", true,  0, 2321.31, false},
    {1, "b1", true,  1, 2312.59, true},
    {1, "b2", true,  2, 2361.53, true},
    {1, "b3", true,  3, 2357.29, true},
    {1, "b4", true,  4, 2382.18, true},
    {1, "b6", true,  6, 2384.86, true},
    {1, "s0", false, 0, 2358.00, false},
    {1, "s1", false, 1, 2396.41, true},
    {1, "s2", false, 2, 2394.08, true},
    {1, "s3", false, 3, 2393.25, true},
    {1, "s4", false, 4, 2390.77, true},
    {1, "s6", false, 6, 2391.94, true},
    // N = 3 (12 cells: k=0,1,2 no fill; k>=3 fill at exact limit)
    {3, "b0", true,  0, 2321.31, false},
    {3, "b1", true,  1, 2312.59, false},
    {3, "b2", true,  2, 2361.53, false},
    {3, "b3", true,  3, 2357.29, true},
    {3, "b4", true,  4, 2382.18, true},
    {3, "b6", true,  6, 2384.86, true},
    {3, "s0", false, 0, 2358.00, false},
    {3, "s1", false, 1, 2396.41, false},
    {3, "s2", false, 2, 2394.08, false},
    {3, "s3", false, 3, 2393.25, true},
    {3, "s4", false, 4, 2390.77, true},
    {3, "s6", false, 6, 2391.94, true},
};

class LimitPenetrationProbe : public pineforge::source::PineStrategyHost {
public:
    bool is_long_;
    double limit_;
    double stop_;
    int close_signal_bar_;

    LimitPenetrationProbe(int n_ticks, bool is_long, double limit,
                          double stop, int close_signal_bar)
        : is_long_(is_long),
          limit_(limit),
          stop_(stop),
          close_signal_bar_(close_signal_bar) {
        pineforge::source::PineStrategyConfig cfg;
        cfg.initial_capital = 1'000'000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        cfg.pyramiding = 1;
        configure_pine_strategy(cfg);
        syminfo_mintick_ = kTick;
        set_syminfo_metadata("backtest_fill_limits_assumption",
                             static_cast<double>(n_ticks));
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("E", is_long_, limit_, stop_, 1.0);
        }
        if (bar_index_ == close_signal_bar_ && position_side_ != PositionSide::FLAT) {
            strategy_close("E");
        }
    }
};

Bar away_bar(int index, double away, int64_t step_ms = k15m) {
    return mk_bar(index, away, away + 0.20, away - 0.20, away, step_ms);
}

Bar probe_bar(int index, double away, double limit, bool is_buy, int k_ticks,
              int64_t step_ms = k15m) {
    const double extreme = price_at_offset_ticks(limit, is_buy, k_ticks);
    if (is_buy) {
        return mk_bar(index, away, away + 0.10, extreme, away, step_ms);
    }
    return mk_bar(index, away, extreme, away - 0.10, away, step_ms);
}

void test_all_36_read_cells() {
    std::printf("test_all_36_read_cells\n");
    for (const auto& cell : kCells) {
        const double away = cell.is_buy ? (cell.limit + 2.0) : (cell.limit - 2.0);
        std::vector<Bar> bars;
        int want_entry_bar = 1;
        int close_signal_bar = 2;
        bars.push_back(away_bar(0, away));
        if (cell.n_ticks > 0 && cell.expect_filled) {
            // Pre-target bar touches the limit (k = 0 < N): must not fill
            // when N > 0; the target bar sits at index 2 with k >= N.
            bars.push_back(probe_bar(1, away, cell.limit, cell.is_buy, 0));
            bars.push_back(probe_bar(2, away, cell.limit, cell.is_buy, cell.k_ticks));
            bars.push_back(away_bar(3, away));
            bars.push_back(away_bar(4, away));
            want_entry_bar = 2;
            close_signal_bar = 3;
        } else {
            bars.push_back(probe_bar(1, away, cell.limit, cell.is_buy, cell.k_ticks));
            bars.push_back(away_bar(2, away));
            bars.push_back(away_bar(3, away));
        }

        LimitPenetrationProbe host(cell.n_ticks, cell.is_buy, cell.limit, kNaN,
                                   close_signal_bar);
        host.run(bars.data(), static_cast<int>(bars.size()));

        std::printf("  N=%d %s (%s k=%d limit=%.2f) -> expect %s\n",
                    cell.n_ticks, cell.name, cell.is_buy ? "buy" : "sell",
                    cell.k_ticks, cell.limit, cell.expect_filled ? "YES" : "NO");
        if (cell.expect_filled) {
            CHECK(host.trade_count() == 1);
            if (host.trade_count() == 1) {
                const Trade& t = host.get_trade(0);
                CHECK(t.entry_bar_index == want_entry_bar);
                CHECK(near(t.entry_price, cell.limit));
                CHECK(t.is_long == cell.is_buy);
            }
        } else {
            CHECK(host.trade_count() == 0);
            CHECK(near(host.live_position_size(), 0.0));
        }
    }
}

void test_boundary_gap_open_through_limit() {
    // TradingView reading, 2026-12-02: an open at or beyond the required distance fills at the open
    std::printf("Open at or beyond the required distance fills at the open\n");
    // Buy limit at 2357.29, N = 3: bar 1 opens at 2357.20 (9 ticks through).
    {
        const double limit = 2357.29;
        const double gap_open = 2357.20;
        const std::vector<Bar> bars = {
            away_bar(0, limit + 2.0),
            mk_bar(1, gap_open, 2358.00, 2357.15, 2357.80),
            away_bar(2, limit + 2.0),
            away_bar(3, limit + 2.0),
        };
        LimitPenetrationProbe host(3, true, limit, kNaN, 2);
        host.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(host.trade_count() == 1);
        if (host.trade_count() == 1) {
            CHECK(host.get_trade(0).entry_bar_index == 1);
            CHECK(near(host.get_trade(0).entry_price, gap_open));
        }
    }
    // Sell limit at 2393.25, N = 3: bar 1 opens at 2393.35 (10 ticks through).
    {
        const double limit = 2393.25;
        const double gap_open = 2393.35;
        const std::vector<Bar> bars = {
            away_bar(0, limit - 2.0),
            mk_bar(1, gap_open, 2393.40, 2392.50, 2392.80),
            away_bar(2, limit - 2.0),
            away_bar(3, limit - 2.0),
        };
        LimitPenetrationProbe host(3, false, limit, kNaN, 2);
        host.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(host.trade_count() == 1);
        if (host.trade_count() == 1) {
            CHECK(host.get_trade(0).entry_bar_index == 1);
            CHECK(near(host.get_trade(0).entry_price, gap_open));
        }
    }
}

void test_boundary_bar_magnifier_on() {
    const double limit = 2357.29;
    const double away = limit + 2.0;
    // Derived from rule 1 and rule 13: the smaller bar touches the
    // limit but never trades three ticks below it.
    const std::vector<Bar> bars = {
        away_bar(0, away, k1m),
        away_bar(1, away, k1m),
        probe_bar(2, away, limit, true, 0, k1m),
        away_bar(3, away, k1m),
        away_bar(4, away, k1m),
        away_bar(5, away, k1m),
    };
    LimitPenetrationProbe host(3, true, limit, kNaN, 1);
    host.run(bars.data(), static_cast<int>(bars.size()),
             "1", "2", true, 4, MagnifierDistribution::ENDPOINTS);
    CHECK(host.last_run_status() == 0 && host.last_error().empty());
    CHECK(host.trade_count() == 0);
    CHECK(host.live_position_size() == 0.0);
}

void test_boundary_stop_limit_orders() {
    std::printf("Activated stop-limit requires penetration\n");
    // expectation corrected: TradingView applies the setting to the activated stop-limit (TradingView reading, 2026-12-02)
    // Buy stop-limit (stop = 2358.00, limit = 2357.29) with N = 3:
    // bar 1 triggers stop at 2358.00 (stays above 2357.29), bar 2 touches
    // the limit without reaching the required distance.
    const double stop = 2358.00;
    const double limit = 2357.29;
    const std::vector<Bar> bars = {
        mk_bar(0, 2356.00, 2356.50, 2355.50, 2356.00),
        mk_bar(1, 2356.00, 2358.50, 2356.00, 2358.20),
        mk_bar(2, 2358.20, 2358.50, limit,   2358.00),
        mk_bar(3, 2358.00, 2358.40, 2357.80, 2358.00),
        mk_bar(4, 2358.00, 2358.40, 2357.80, 2358.00),
    };
    LimitPenetrationProbe strategy(3, true, limit, stop, 3);
    strategy.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(strategy.last_run_status() == 0);
    CHECK(strategy.trade_count() == 0);
    CHECK(near(strategy.live_position_size(), 0.0));
}

#ifdef PINEFORGE_HAS_LIMIT_FILL_PENETRATION_V1
class BareLimitHost final : public NativeStrategyHost {
public:
    double units_ = 1.0;
    double limit_ = 0.0;
    bool fill_through_ = false;
    bool ignore_penetration_ = false;
    int bar_count_ = 0;

    void on_native_run_begin() override { bar_count_ = 0; }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (bar_count_++ != 0) return;
        native_order::Request req;
        req.intent = native_order::Transact{units_};
        req.label = "bare_limit";
        req.trigger = native_order::Limit{limit_, fill_through_, ignore_penetration_};
        (void)submit(req);
    }
};

NativeRunSpec make_bare_spec(const char* key, std::uint32_t penetration_ticks,
                             std::uint32_t slippage_ticks = 0u) {
    NativeRunSpec s;
    s.identity = {key, 1};
    s.input_tf = "15";
    s.script_tf = "15";
    s.tickerid = "TEST:LIMIT";
    s.timezone = "UTC";
    s.session = "24x7";
    s.initial_capital = 1'000'000.0;
    s.point_value = 1.0;
    s.account_fx = 1.0;
    s.price_tick = kTick;
    s.slippage_ticks = slippage_ticks;
    s.fee_kind = NativeFeeKind::Percent;
    s.fee_value = 0.0;
    s.limit_fill_penetration_ticks = penetration_ticks;
    return s;
}

void test_generic_kernel_option() {
    std::printf("test_generic_kernel_option\n");
    NativeRunSpec def;
    CHECK(def.limit_fill_penetration_ticks == 0u);

    const NativeRunSpec s0 = make_bare_spec("bare-digest", 0u);
    const NativeRunSpec s3 = make_bare_spec("bare-digest", 3u);
    CHECK(validate_native_run_spec(s0).ok());
    CHECK(validate_native_run_spec(s3).ok());
    CHECK(native_run_spec_digest(s0) != native_run_spec_digest(s3));

    const struct {
        const char* key;
        bool is_buy;
        double limit;
        std::uint32_t n;
        int k;
        bool fill_through;
        bool ignore_penetration;
        bool expect_fill;
    } cases[] = {
        {"bare-buy-n3-k2",        true,  2357.29, 3u, 2, false, false, false},
        {"bare-buy-n3-k3",        true,  2357.29, 3u, 3, false, false, true},
        {"bare-sell-n3-k2",       false, 2393.25, 3u, 2, false, false, false},
        {"bare-sell-n3-k3",       false, 2393.25, 3u, 3, false, false, true},
        // expectation corrected: true -> false, because rule 13 requires three ticks beyond the limit, even for a fill-through.
        {"bare-mit-n3-k0",        true,  2357.29, 3u, 0, true,  false, false},
        {"bare-ignore-pen-n3-k0", true,  2357.29, 3u, 0, false, true,  true},
    };
    for (const auto& c : cases) {
        const double away = c.is_buy ? (c.limit + 2.0) : (c.limit - 2.0);
        const std::vector<Bar> bars = {
            away_bar(0, away),
            probe_bar(1, away, c.limit, c.is_buy, c.k),
        };
        BareLimitHost h;
        h.units_ = c.is_buy ? 1.0 : -1.0;
        h.limit_ = c.limit;
        h.fill_through_ = c.fill_through;
        h.ignore_penetration_ = c.ignore_penetration;
        CHECK(h.configure_native(make_bare_spec(c.key, c.n)).status
              == NativeSetupStatus::Applied);
        h.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(h.native_state().kind == NativeLifecycleKind::Completed);
        const auto pos = h.physical_position();
        if (c.expect_fill) {
            CHECK(pos.lot_count == 1u);
            CHECK(near(pos.signed_units, h.units_));
            CHECK(near(pos.average_price, c.limit));
        } else {
            CHECK(pos.lot_count == 0u);
            CHECK(near(pos.signed_units, 0.0));
        }
    }

    // The open is inside the limit but less than a tick through it.
    {
        const double half_tick_limit = std::nextafter(100.005, 0.0);
        const double open_inside = 100.003;
        const std::vector<Bar> bars = {
            away_bar(0, 102.00),
            mk_bar(1, open_inside, 100.50, open_inside, 100.20),
        };
        BareLimitHost h;
        h.units_ = 1.0;
        h.limit_ = half_tick_limit;
        CHECK(h.configure_native(make_bare_spec("bare-d2-plain-half-tick", 1u)).status
              == NativeSetupStatus::Applied);
        h.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(h.native_state().kind == NativeLifecycleKind::Completed);
        const auto pos = h.physical_position();
        CHECK(pos.lot_count == 0u);
        CHECK(near(pos.signed_units, 0.0));
    }
}

class DualLimitProbe : public pineforge::source::PineStrategyHost {
public:
    double limit_;
    explicit DualLimitProbe(int n_ticks, double limit) : limit_(limit) {
        pineforge::source::PineStrategyConfig cfg;
        cfg.initial_capital = 1'000'000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        cfg.pyramiding = 2;
        configure_pine_strategy(cfg);
        syminfo_mintick_ = kTick;
        set_syminfo_metadata("backtest_fill_limits_assumption",
                             static_cast<double>(n_ticks));
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("E1", true, limit_, kNaN, 1.0);
            strategy_entry("E2", true, limit_, kNaN, 1.0);
        }
        if (bar_index_ == 2 && position_side_ != PositionSide::FLAT) {
            strategy_close_all();
        }
    }
};

class BareDualLimitHost final : public NativeStrategyHost {
public:
    double limit_ = 0.0;
    int bar_count_ = 0;

    void on_native_run_begin() override { bar_count_ = 0; }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (bar_count_++ != 0) return;
        for (const char* label : {"bare_l1", "bare_l2"}) {
            native_order::Request req;
            req.intent = native_order::Transact{1.0};
            req.label = label;
            req.trigger = native_order::Limit{limit_, false};
            (void)submit(req);
        }
    }
};

void test_boundary_second_same_level_limit() {
    // derived: both requests reach the required distance; keep the shared crossing's price.
    std::printf("BOUNDARY [TradingView not read; this change leaves it as it was]: "
                "second same-level limit at N > 0 (F2)\n");
    const double limit = 2357.29;
    const std::vector<Bar> bars = {
        away_bar(0, 2359.29),
        mk_bar(1, 2359.29, 2359.39, 2357.20, 2359.29),
        away_bar(2, 2359.29),
        away_bar(3, 2359.29),
    };
    for (int n_ticks : {0, 3}) {
        DualLimitProbe host(n_ticks, limit);
        host.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(host.trade_count() == 2);
        if (host.trade_count() == 2) {
            for (int i = 0; i < 2; ++i) {
                CHECK(host.get_trade(i).entry_bar_index == 1);
                CHECK(near(host.get_trade(i).entry_price, limit));
            }
        }
    }
    BareDualLimitHost bare;
    bare.limit_ = limit;
    CHECK(bare.configure_native(make_bare_spec("bare-dual-n3", 3u)).status
          == NativeSetupStatus::Applied);
    bare.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(bare.native_state().kind == NativeLifecycleKind::Completed);
    const auto pos = bare.physical_position();
    CHECK(pos.lot_count == 2u);
    CHECK(near(pos.signed_units, 2.0));
    CHECK(near(pos.average_price, limit));
}

void test_quantized_penetration_and_off_grid_level() {
    std::puts("measured on TradingView with owned scripts on 2026-12-03: rounded away from the market, then the setting applies as for an on-grid limit");
    const auto no_fill = [](LimitPenetrationProbe& probe) {
        return probe.last_run_status() == 0 && probe.trade_count() == 0
            && near(probe.live_position_size(), 0.0);
    };
    {
        const std::vector<Bar> buy_bars = {
            away_bar(0, 2359.00),
            mk_bar(1, 2359.00, 2359.10, 2357.286, 2359.00),
            away_bar(2, 2359.00),
            away_bar(3, 2359.00),
        };
        for (int n_ticks : {0, 1, 3}) {
            LimitPenetrationProbe host(n_ticks, true, 2357.296, kNaN, 2);
            host.run(buy_bars.data(), static_cast<int>(buy_bars.size()));
            CHECK(n_ticks == 0 ? host.trade_count() == 1 : no_fill(host));
            if (n_ticks == 0 && host.trade_count() == 1) {
                CHECK(host.get_trade(0).entry_bar_index == 1);
                CHECK(near(host.get_trade(0).entry_price, 2357.29));
            }
        }
    }
    // Sell off-grid limit 2393.254 (quantized limit tick 2393.26): raw high
    // 2393.256 prints the rounded sell limit, so only setting 0 fills.
    {
        const std::vector<Bar> sell_bars = {
            away_bar(0, 2391.25),
            mk_bar(1, 2391.25, 2393.256, 2391.15, 2391.25),
            away_bar(2, 2391.25),
            away_bar(3, 2391.25),
        };
        for (int n_ticks : {0, 1, 3}) {
            LimitPenetrationProbe host(n_ticks, false, 2393.254, kNaN, 2);
            host.run(sell_bars.data(), static_cast<int>(sell_bars.size()));
            CHECK(n_ticks == 0 ? host.trade_count() == 1 : no_fill(host));
            if (n_ticks == 0 && host.trade_count() == 1) {
                CHECK(host.get_trade(0).entry_bar_index == 1);
                CHECK(near(host.get_trade(0).entry_price, 2393.26));
            }
        }
    }
    // Sub-tick extremes on on-grid limits (adapter applies Pine's half-tick
    // rounding; TradingView not read; a k = 0 extreme no longer fills at N > 0,
    // where the touch rule would fill it): the Pine adapter passes its half-up trigger threshold (source_trigger_threshold)
    // to the generic kernel at every N. For sell limit 25.05 at N = 1, raw
    // high 25.054 prints 25.05 (k = 0 -> no fill) while 25.055 and 25.06 print
    // 25.06 (k = 1 -> fill at 25.05). For buy limit 25.05 at N = 1, raw lows
    // 25.046 and 25.045 print 25.05 (k = 0 -> no fill) while 25.04 prints
    // 25.04 (k = 1 -> fill at 25.05).
    {
        // Sell side: on-grid limit 25.05.
        const std::vector<Bar> n0_touch_bars = {
            away_bar(0, 24.00),
            mk_bar(1, 24.00, 25.045, 23.90, 24.00),
            away_bar(2, 24.00),
            away_bar(3, 24.00),
        };
        LimitPenetrationProbe n0_sell(0, false, 25.05, kNaN, 2);
        n0_sell.run(n0_touch_bars.data(), static_cast<int>(n0_touch_bars.size()));
        CHECK(n0_sell.trade_count() == 1);
        if (n0_sell.trade_count() == 1) {
            CHECK(n0_sell.get_trade(0).entry_bar_index == 1);
            CHECK(near(n0_sell.get_trade(0).entry_price, 25.05));
        }

        const std::vector<Bar> miss_bars = {
            away_bar(0, 24.00),
            mk_bar(1, 24.00, 25.054, 23.90, 24.00),
            away_bar(2, 24.00),
            away_bar(3, 24.00),
        };
        LimitPenetrationProbe miss_host(1, false, 25.05, kNaN, 2);
        miss_host.run(miss_bars.data(), static_cast<int>(miss_bars.size()));
        CHECK(miss_host.trade_count() == 0);
        CHECK(near(miss_host.live_position_size(), 0.0));

        for (double hit_high : {25.055, 25.06}) {
            const std::vector<Bar> sell_hit_bars = {
                away_bar(0, 24.00),
                mk_bar(1, 24.00, hit_high, 23.90, 24.00),
                away_bar(2, 24.00),
                away_bar(3, 24.00),
            };
            LimitPenetrationProbe hit_sell(1, false, 25.05, kNaN, 2);
            hit_sell.run(sell_hit_bars.data(), static_cast<int>(sell_hit_bars.size()));
            CHECK(hit_sell.trade_count() == 1);
            if (hit_sell.trade_count() == 1) {
                CHECK(hit_sell.get_trade(0).entry_bar_index == 1);
                CHECK(near(hit_sell.get_trade(0).entry_price, 25.05));
            }
        }
    }
    {
        // Buy side: on-grid limit 25.05.
        const std::vector<Bar> n0_touch_bars = {
            away_bar(0, 26.00),
            mk_bar(1, 26.00, 26.10, 25.054, 26.00),
            away_bar(2, 26.00),
            away_bar(3, 26.00),
        };
        LimitPenetrationProbe n0_buy(0, true, 25.05, kNaN, 2);
        n0_buy.run(n0_touch_bars.data(), static_cast<int>(n0_touch_bars.size()));
        CHECK(n0_buy.trade_count() == 1);
        if (n0_buy.trade_count() == 1) {
            CHECK(n0_buy.get_trade(0).entry_bar_index == 1);
            CHECK(near(n0_buy.get_trade(0).entry_price, 25.05));
        }

        for (double sub_low : {25.046, 25.045}) {
            const std::vector<Bar> miss_bars = {
                away_bar(0, 26.00),
                mk_bar(1, 26.00, 26.10, sub_low, 26.00),
                away_bar(2, 26.00),
                away_bar(3, 26.00),
            };
            LimitPenetrationProbe miss_host(1, true, 25.05, kNaN, 2);
            miss_host.run(miss_bars.data(), static_cast<int>(miss_bars.size()));
            CHECK(miss_host.trade_count() == 0);
            CHECK(near(miss_host.live_position_size(), 0.0));
        }
        const std::vector<Bar> buy_hit_bars = {
            away_bar(0, 26.00),
            mk_bar(1, 26.00, 26.10, 25.04, 26.00),
            away_bar(2, 26.00),
            away_bar(3, 26.00),
        };
        LimitPenetrationProbe hit_buy(1, true, 25.05, kNaN, 2);
        hit_buy.run(buy_hit_bars.data(), static_cast<int>(buy_hit_bars.size()));
        CHECK(hit_buy.trade_count() == 1);
        if (hit_buy.trade_count() == 1) {
            CHECK(hit_buy.get_trade(0).entry_bar_index == 1);
            CHECK(near(hit_buy.get_trade(0).entry_price, 25.05));
        }
    }
}

class ExitLimitProbe : public pineforge::source::PineStrategyHost {
public:
    double exit_limit_;
    bool coof_;
    ExitLimitProbe(int n_ticks, double exit_limit, bool coof)
        : exit_limit_(exit_limit), coof_(coof) {
        pineforge::source::PineStrategyConfig cfg;
        cfg.initial_capital = 1'000'000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        cfg.pyramiding = 1;
        cfg.calc_on_order_fills = coof;
        configure_pine_strategy(cfg);
        syminfo_mintick_ = kTick;
        set_syminfo_metadata("backtest_fill_limits_assumption",
                             static_cast<double>(n_ticks));
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT) {
            strategy_entry("E", true, kNaN, kNaN, 1.0);
        }
        if (coof_) {
            if (position_side_ == PositionSide::LONG) {
                strategy_exit("X", "E", exit_limit_, kNaN);
            }
        } else if (bar_index_ == 1 && position_side_ == PositionSide::LONG) {
            strategy_exit("X", "E", exit_limit_, kNaN);
        }
    }
};

class OrderLimitProbe : public pineforge::source::PineStrategyHost {
public:
    double limit_;
    OrderLimitProbe(int n_ticks, double limit) : limit_(limit) {
        pineforge::source::PineStrategyConfig cfg;
        cfg.initial_capital = 1'000'000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        cfg.pyramiding = 1;
        configure_pine_strategy(cfg);
        syminfo_mintick_ = kTick;
        set_syminfo_metadata("backtest_fill_limits_assumption",
                             static_cast<double>(n_ticks));
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_order("O", true, 1.0, limit_, kNaN);
        }
        if (bar_index_ == 2 && position_side_ != PositionSide::FLAT) {
            strategy_close_all();
        }
    }
};

void test_boundary_unread_limit_paths() {
    // expectation corrected: TradingView applies the setting to the strategy.exit limit leg (TradingView reading, 2026-12-02)
    std::printf("strategy.exit limit leg at zero and three ticks\n");
    {
        const std::vector<Bar> bars = {
            away_bar(0, 2390.00),
            away_bar(1, 2390.00),
            mk_bar(2, 2390.00, 2400.02, 2389.90, 2395.00),
            away_bar(3, 2390.00),
        };
        for (int n_ticks : {0, 3}) {
            ExitLimitProbe strategy(n_ticks, 2400.00, false);
            strategy.run(bars.data(), static_cast<int>(bars.size()));
            CHECK(strategy.last_run_status() == 0);
            const int expected_trades = n_ticks == 0 ? 1 : 0;
            CHECK(strategy.trade_count() == expected_trades);
            if (n_ticks == 0 && strategy.trade_count() == 1) {
                CHECK(strategy.get_trade(0).exit_bar_index == 2);
                CHECK(near(strategy.get_trade(0).exit_price, 2400.00));
            }
            CHECK(near(strategy.live_position_size(), n_ticks == 0 ? 0.0 : 1.0));
        }
    }
    // expectation corrected: TradingView applies the setting to the strategy.order limit (TradingView reading, 2026-12-02)
    std::printf("strategy.order limit at zero and three ticks\n");
    {
        const double limit = 2357.29;
        const std::vector<Bar> bars = {
            away_bar(0, limit + 2.0),
            probe_bar(1, limit + 2.0, limit, true, 0),
            away_bar(2, limit + 2.0),
            away_bar(3, limit + 2.0),
        };
        for (int n_ticks : {0, 3}) {
            OrderLimitProbe strategy(n_ticks, limit);
            strategy.run(bars.data(), static_cast<int>(bars.size()));
            CHECK(strategy.last_run_status() == 0);
            const int expected_trades = n_ticks == 0 ? 1 : 0;
            CHECK(strategy.trade_count() == expected_trades);
            if (n_ticks == 0 && strategy.trade_count() == 1) {
                CHECK(strategy.get_trade(0).entry_bar_index == 1);
                CHECK(near(strategy.get_trade(0).entry_price, limit));
            }
            CHECK(near(strategy.live_position_size(), 0.0));
        }
    }
    // Derived from rules 1 and 13: the high of 25.045 is tick 2505, so it does not reach tick 2508.
    std::printf("Exit limit placed during fill recalculation at zero and three ticks (F4)\n");
    {
        const std::vector<Bar> bars = {
            mk_bar(0, 25.00, 25.01, 24.99, 25.00),
            mk_bar(1, 25.00, 25.045, 25.00, 25.02),
            mk_bar(2, 25.00, 25.01, 24.99, 25.00),
        };
        for (int n_ticks : {0, 3}) {
            ExitLimitProbe host(n_ticks, 25.05, true);
            host.run(bars.data(), static_cast<int>(bars.size()));
            CHECK(host.last_run_status() == 0);
            // expectation corrected: 1 trade -> 0 at N = 3, because rule 13 also applies during fill recalculation.
            CHECK(host.trade_count() == (n_ticks == 0 ? 1 : 0));
            if (n_ticks == 0 && host.trade_count() == 1) {
                CHECK(host.get_trade(0).exit_bar_index == 1);
                CHECK(near(host.get_trade(0).exit_price, 25.05));
            }
            CHECK(near(host.live_position_size(), n_ticks == 0 ? 0.0 : 1.0));
        }
    }
    // TradingView reading (2026-12-02): fill count at the open.
    // The price on the later crossing is derived from rule 13.
    std::printf("Open two ticks beyond with three required\n");
    {
        // Buy: at N = 3 the low qualifies, so the fill moves from 2357.27 to 2357.29.
        const std::vector<Bar> buy_bars = {
            away_bar(0, 2359.29),
            mk_bar(1, 2357.27, 2358.00, 2357.20, 2357.80),
            away_bar(2, 2359.29),
            away_bar(3, 2359.29),
        };
        for (int n_ticks : {0, 3}) {
            LimitPenetrationProbe strategy(n_ticks, true, 2357.29, kNaN, 2);
            strategy.run(buy_bars.data(), static_cast<int>(buy_bars.size()));
            CHECK(strategy.trade_count() == 1);
            if (strategy.trade_count() == 1) {
                CHECK(strategy.get_trade(0).entry_bar_index == 1);
                CHECK(near(strategy.get_trade(0).entry_price, n_ticks == 0 ? 2357.27 : 2357.29));
            }
        }
        // Sell: at N = 3 the high qualifies, so the fill moves from 2393.27 to 2393.25.
        const std::vector<Bar> sell_bars = {
            away_bar(0, 2391.25),
            mk_bar(1, 2393.27, 2393.35, 2392.50, 2392.80),
            away_bar(2, 2391.25),
            away_bar(3, 2391.25),
        };
        for (int n_ticks : {0, 3}) {
            LimitPenetrationProbe strategy(n_ticks, false, 2393.25, kNaN, 2);
            strategy.run(sell_bars.data(), static_cast<int>(sell_bars.size()));
            CHECK(strategy.trade_count() == 1);
            if (strategy.trade_count() == 1) {
                CHECK(strategy.get_trade(0).entry_bar_index == 1);
                CHECK(near(strategy.get_trade(0).entry_price, n_ticks == 0 ? 2393.27 : 2393.25));
            }
        }
    }
}

void test_magnifier_off_nondefault_samples() {
    std::printf("test_magnifier_off_nondefault_samples (F5)\n");
    const double limit = 2357.29;
    const double away = limit + 2.0;
    // Bar 1 touches exact limit (k = 0 < N = 3); bar 2 penetrates 3 ticks.
    // With bar_magnifier = false and non-default samples = 8, adapter and
    // kernel must agree that no intrabar path is active, so bar 1 does not
    // fill and bar 2 fills at the limit.
    const std::vector<Bar> bars = {
        away_bar(0, away),
        probe_bar(1, away, limit, true, 0),
        probe_bar(2, away, limit, true, 3),
        away_bar(3, away),
        away_bar(4, away),
    };
    LimitPenetrationProbe host(3, true, limit, kNaN, 3);
    host.run(bars.data(), static_cast<int>(bars.size()),
             "15", "15", false, 8, MagnifierDistribution::ENDPOINTS);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() == 1) {
        CHECK(host.get_trade(0).entry_bar_index == 2);
        CHECK(near(host.get_trade(0).entry_price, limit));
    }
}

void test_f5_intrabar_active_matrix() {
    std::printf("test_f5_intrabar_active_matrix (F5)\n");
    const double limit = 2357.29;
    const double away = limit + 2.0;
    const std::vector<Bar> touch_bars = {
        away_bar(0, away),
        probe_bar(1, away, limit, true, 0),
    };
    const std::vector<Bar> pen_bars = {
        away_bar(0, away),
        probe_bar(1, away, limit, true, 0),
        probe_bar(2, away, limit, true, 3),
    };

    auto run_bare = [&](const NativeRunSpec& spec, const std::vector<Bar>& bars,
                        bool expect_fill) {
        BareLimitHost h;
        h.units_ = 1.0;
        h.limit_ = limit;
        h.fill_through_ = false;
        CHECK(h.configure_native(spec).status == NativeSetupStatus::Applied);
        h.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(h.native_state().kind == NativeLifecycleKind::Completed);
        const auto pos = h.physical_position();
        if (expect_fill) {
            CHECK(pos.lot_count == 1u);
            CHECK(near(pos.signed_units, 1.0));
            CHECK(near(pos.average_price, limit));
        } else {
            CHECK(pos.lot_count == 0u);
            CHECK(near(pos.signed_units, 0.0));
        }
    };

    // 1. Magnifier off (IntrabarPath::none): k = 0 does not fill; k = 3 fills.
    run_bare(make_bare_spec("f5-none-k0", 3u), touch_bars, false);
    run_bare(make_bare_spec("f5-none-k3", 3u), pen_bars, true);

    // 2. Magnifier off / inert lower_tf with empty owned bars: penetration stays active.
    auto make_lower_spec = [](const char* key, const std::vector<Bar>& lower_bars) {
        NativeRunSpec s = make_bare_spec(key, 3u);
        IntrabarPath::lower_tf lower;
        lower.tf = "1";
        lower.bars = lower_bars;
        lower.samples = 4;
        lower.distribution = MagnifierDistribution::ENDPOINTS;
        lower.volume_weighted = false;
        lower.volume_weighted_min_samples = 2;
        lower.volume_weighted_max_samples = 64;
        lower.sample_eligibility = IntrabarPath::SampleEligibility::ContinuousSegments;
        s.intrabar.value = lower;
        return s;
    };
    run_bare(make_lower_spec("f5-lower-empty-k0", {}), touch_bars, false);
    run_bare(make_lower_spec("f5-lower-empty-k3", {}), pen_bars, true);

    // A touch on a smaller bar also falls short.
    std::vector<Bar> owned_lower;
    owned_lower.reserve(30);
    for (int i = 0; i < 30; ++i) {
        owned_lower.push_back(i == 15
            ? probe_bar(i, away, limit, true, 0, k1m)
            : away_bar(i, away, k1m));
    }
    run_bare(make_lower_spec("f5-lower-nonempty-k0", owned_lower),
             touch_bars, false);

    // The synthesized path requires the same depth.
    {
        NativeRunSpec s = make_bare_spec("f5-synth-k0", 3u);
        IntrabarPath::synthesized synth;
        synth.samples = 4;
        synth.distribution = MagnifierDistribution::ENDPOINTS;
        synth.volume_weighted = false;
        synth.volume_weighted_min_samples = 2;
        synth.volume_weighted_max_samples = 64;
        s.intrabar.value = synth;
        run_bare(s, touch_bars, false);
    }
    {
        // The same touch on a Pine chart leaves the order waiting.
        const std::vector<Bar> chart_bars = {
            away_bar(0, away),
            probe_bar(1, away, limit, true, 0),
            away_bar(2, away),
            away_bar(3, away),
        };
        LimitPenetrationProbe host(3, true, limit, kNaN, 1);
        host.run(chart_bars.data(), static_cast<int>(chart_bars.size()),
                 "15", "15", true, 4, MagnifierDistribution::ENDPOINTS);
        CHECK(host.last_run_status() == 0 && host.last_error().empty());
        CHECK(host.trade_count() == 0);
        CHECK(host.live_position_size() == 0.0);
        CHECK(host.pending_order_count() == 1);
    }

    // 5. Rule 1 keeps the same limit trigger on smaller bars. Input 2
    // only touches; input 4 reaches the required distance on chart bar 2.
    {
        const std::vector<Bar> bars = {
            away_bar(0, away, k1m),
            away_bar(1, away, k1m),
            probe_bar(2, away, limit, true, 0, k1m),
            away_bar(3, away, k1m),
            probe_bar(4, away, limit, true, 3, k1m),
            away_bar(5, away, k1m),
            away_bar(6, away, k1m),
            away_bar(7, away, k1m),
            away_bar(8, away, k1m),
            away_bar(9, away, k1m),
        };
        LimitPenetrationProbe off_host(3, true, limit, kNaN, 3);
        off_host.run(bars.data(), static_cast<int>(bars.size()),
                     "1", "2", false, 8, MagnifierDistribution::ENDPOINTS);
        CHECK(off_host.trade_count() == 1);
        if (off_host.trade_count() == 1) {
            CHECK(off_host.get_trade(0).entry_bar_index == 2);
            CHECK(near(off_host.get_trade(0).entry_price, limit));
        }
        LimitPenetrationProbe on_host(3, true, limit, kNaN, 3);
        on_host.run(bars.data(), static_cast<int>(bars.size()),
                    "1", "2", true, 4, MagnifierDistribution::ENDPOINTS);
        CHECK(on_host.last_run_status() == 0 && on_host.last_error().empty());
        CHECK(on_host.trade_count() == 1);
        if (on_host.trade_count() == 1) {
            CHECK(on_host.get_trade(0).entry_bar_index == 2);
            CHECK(near(on_host.get_trade(0).entry_price, limit));
        }
    }
}

class DirectConfigProbe : public pineforge::source::PineStrategyHost {
public:
    double limit_;
    double tick_;
    bool use_order_;
    DirectConfigProbe(int cfg_n, double limit, double tick = kTick, bool use_order = false)
        : limit_(limit), tick_(tick), use_order_(use_order) {
        pineforge::source::PineStrategyConfig cfg;
        cfg.initial_capital = 1'000'000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        cfg.pyramiding = 1;
        cfg.backtest_fill_limits_assumption = cfg_n;
        configure_pine_strategy(cfg);
        syminfo_mintick_ = tick_;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            if (use_order_) {
                strategy_order("O", true, 1.0, limit_, kNaN);
            } else {
                strategy_entry("E", true, limit_, kNaN, 1.0);
            }
        }
        if (bar_index_ == 2 && position_side_ != PositionSide::FLAT) {
            strategy_close_all();
        }
    }
};

void test_negative_and_nonfinite_assumption_clamped() {
    std::printf("test_negative_and_nonfinite_assumption_clamped (F6)\n");
    const double limit = 2357.29;
    const double away = limit + 2.0;
    const std::vector<Bar> bars = {
        away_bar(0, away),
        probe_bar(1, away, limit, true, 0),
        away_bar(2, away),
        away_bar(3, away),
    };
    DirectConfigProbe base(0, limit);
    base.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(base.last_run_status() == 0);
    CHECK(base.trade_count() == 1);
    const std::uint64_t base_hash = base.broker_state_hash();

    DirectConfigProbe neg_cfg(-1, limit);
    neg_cfg.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(neg_cfg.last_run_status() == 0);
    CHECK(neg_cfg.trade_count() == 1);
    CHECK(neg_cfg.broker_state_hash() == base_hash);

    for (double bad : {-3.0, kNaN, -std::numeric_limits<double>::infinity(),
                       std::numeric_limits<double>::infinity()}) {
        DirectConfigProbe meta_bad(0, limit);
        meta_bad.set_syminfo_metadata("backtest_fill_limits_assumption", bad);
        meta_bad.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(meta_bad.last_run_status() == 0);
        CHECK(meta_bad.trade_count() == 1);
        CHECK(meta_bad.broker_state_hash() == base_hash);
    }
}

// An override takes the place of the declared number, a negative one leaves it.
// The low of bar 1 is the limit itself: a price has passed it by 0 ticks, never by 1.
void test_override_of_the_declared_number() {
    std::printf("test_override_of_the_declared_number\n");
    const double limit = 2357.29;
    const double away = limit + 2.0;
    const std::vector<Bar> bars = {
        away_bar(0, away),
        probe_bar(1, away, limit, true, 0),
        away_bar(2, away),
        away_bar(3, away),
    };
    const struct { int declared, given, trades; } rows[] = {{1, -1, 0}, {1, 0, 1}, {0, 1, 0}};
    for (const auto& row : rows) {
        DirectConfigProbe host(row.declared, limit);
        pineforge::source::StrategyOverrides overrides;
        overrides.backtest_fill_limits_assumption = row.given;
        host.set_strategy_override(overrides);
        host.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(host.last_run_status() == 0);
        CHECK(host.trade_count() == row.trades);
    }
}

void test_checked_overflow_at_positive_n() {
    std::printf("test_checked_overflow_at_positive_n (F7)\n");
    const std::vector<Bar> bars = {
        away_bar(0, 100.0),
        away_bar(1, 100.0),
        away_bar(2, 100.0),
    };
    // expectation corrected: refused -> taken, because an order at a finite price of any size is an
    // order like any other (#1746). strategy.entry at 1e308 with N = 1 acts as with N = 0.
    DirectConfigProbe entry_n0(0, 1e308);
    entry_n0.run(bars.data(), static_cast<int>(bars.size()));
    DirectConfigProbe entry_n1(1, 1e308);
    entry_n1.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(entry_n0.last_run_status() == 0);
    CHECK(entry_n1.last_run_status() == 0);
    CHECK(entry_n1.trade_count() == 0);
    CHECK(entry_n1.last_error() == entry_n0.last_error());
    CHECK(entry_n1.physical_position().lot_count == 1u);
    CHECK(entry_n0.physical_position().lot_count == 1u);

    // The same with a tick that is no decimal number: 1e308 / (1/3) is beyond a double.
    DirectConfigProbe nondec_n0(0, 1e308, 1.0 / 3.0);
    nondec_n0.run(bars.data(), static_cast<int>(bars.size()));
    DirectConfigProbe nondec_n1(1, 1e308, 1.0 / 3.0);
    nondec_n1.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(nondec_n0.last_run_status() == 0);
    CHECK(nondec_n1.last_run_status() == 0);
    CHECK(nondec_n1.trade_count() == 0);
    CHECK(nondec_n1.last_error() == nondec_n0.last_error());
    CHECK(nondec_n1.physical_position().lot_count == 1u);
    CHECK(nondec_n0.physical_position().lot_count == 1u);

    // strategy.order at 1e308 with N = 1 acts as with N = 0.
    DirectConfigProbe order_n0(0, 1e308, kTick, true);
    order_n0.run(bars.data(), static_cast<int>(bars.size()));
    DirectConfigProbe order_n1(1, 1e308, kTick, true);
    order_n1.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(order_n0.last_run_status() == 0);
    CHECK(order_n1.last_run_status() == 0);
    CHECK(order_n1.trade_count() == 0);
    CHECK(order_n1.last_error() == order_n0.last_error());
    CHECK(order_n1.physical_position().lot_count == 1u);
    CHECK(order_n0.physical_position().lot_count == 1u);

    // The bare host counts a finite price without Pine's quotient admission check.
    BareLimitHost bare;
    bare.units_ = 1.0;
    bare.limit_ = 1e308;
    bare.fill_through_ = false;
    CHECK(bare.configure_native(make_bare_spec("bare-overflow-n1", 1u)).status
          == NativeSetupStatus::Applied);
    bare.run(bars.data(), static_cast<int>(bars.size()));
    CHECK(bare.native_state().kind == NativeLifecycleKind::Completed);
    // expectation corrected: 0 -> 1, because of rule 12a (6), points 1 and 3: held at the largest whole number, one step per tick.
    // This buy limit is counted once. Nothing wraps, and it stays above 100 even with one tick of penetration.
    CHECK(bare.physical_position().lot_count == 1u);
}

// The main line's depth check for a crossing applies at the open too.
void test_open_waits_for_depth() {
    BareLimitHost host;
    host.limit_ = 100;
    const Bar bars[] = {away_bar(0, 102), mk_bar(1, 100, 101, 100, 101),
                        mk_bar(2, 99.98, 101, 99.98, 101)};
    CHECK(host.configure_native(make_bare_spec("wait-for-depth", 2u)).status
          == NativeSetupStatus::Applied);
    host.run(bars, 3);
    CHECK(host.native_state().kind == NativeLifecycleKind::Completed);
    const auto pos = host.physical_position();
    CHECK(pos.lot_count == 1u);
    CHECK(near(pos.average_price, 99.98)); // 100 - 2 * 0.01 = 99.98.
}

void test_boundary_open_at_exact_limit() {
    std::printf("Bar opens at the limit with no further penetration\n");
    // expectation corrected: TradingView applies the setting to the open (TradingView reading, 2026-12-02)
    // Buy limit 2357.29, bar 1 opens at 2357.29 and never trades below it.
    // N = 0 fills at the open; N = 3 leaves the order resting.
    {
        const double limit = 2357.29;
        const std::vector<Bar> bars = {
            away_bar(0, limit + 2.0),
            mk_bar(1, limit, limit + 0.70, limit, limit + 0.50),
            away_bar(2, limit + 2.0),
            away_bar(3, limit + 2.0),
        };
        for (int n_ticks : {0, 3}) {
            LimitPenetrationProbe strategy(n_ticks, true, limit, kNaN, 2);
            strategy.run(bars.data(), static_cast<int>(bars.size()));
            CHECK(strategy.last_run_status() == 0);
            CHECK(strategy.trade_count() == (n_ticks == 0 ? 1 : 0));
            if (n_ticks == 0 && strategy.trade_count() == 1) {
                CHECK(strategy.get_trade(0).entry_bar_index == 1);
                CHECK(near(strategy.get_trade(0).entry_price, limit));
            }
            CHECK(near(strategy.live_position_size(), 0.0));
        }
        BareLimitHost bare;
        bare.units_ = 1.0;
        bare.limit_ = limit;
        CHECK(bare.configure_native(make_bare_spec("bare-open-at-limit-buy-n3", 3u)).status
              == NativeSetupStatus::Applied);
        bare.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(bare.native_state().kind == NativeLifecycleKind::Completed);
        const auto pos = bare.physical_position();
        CHECK(pos.lot_count == 0u);
        CHECK(near(pos.signed_units, 0.0));
    }
    // expectation corrected: TradingView applies the setting to the open (TradingView reading, 2026-12-02)
    // Sell limit 2393.25, bar 1 opens at 2393.25 and never trades above it.
    // N = 0 fills at the open; N = 3 leaves the order resting.
    {
        const double limit = 2393.25;
        const std::vector<Bar> bars = {
            away_bar(0, limit - 2.0),
            mk_bar(1, limit, limit, limit - 0.70, limit - 0.50),
            away_bar(2, limit - 2.0),
            away_bar(3, limit - 2.0),
        };
        for (int n_ticks : {0, 3}) {
            LimitPenetrationProbe strategy(n_ticks, false, limit, kNaN, 2);
            strategy.run(bars.data(), static_cast<int>(bars.size()));
            CHECK(strategy.last_run_status() == 0);
            CHECK(strategy.trade_count() == (n_ticks == 0 ? 1 : 0));
            if (n_ticks == 0 && strategy.trade_count() == 1) {
                CHECK(strategy.get_trade(0).entry_bar_index == 1);
                CHECK(near(strategy.get_trade(0).entry_price, limit));
            }
            CHECK(near(strategy.live_position_size(), 0.0));
        }
        BareLimitHost bare;
        bare.units_ = -1.0;
        bare.limit_ = limit;
        CHECK(bare.configure_native(make_bare_spec("bare-open-at-limit-sell-n3", 3u)).status
              == NativeSetupStatus::Applied);
        bare.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(bare.native_state().kind == NativeLifecycleKind::Completed);
        const auto pos = bare.physical_position();
        CHECK(pos.lot_count == 0u);
        CHECK(near(pos.signed_units, 0.0));
    }
}

class OmittedOffsetTrailExitProbe : public pineforge::source::PineStrategyHost {
public:
    std::uint64_t seen_ordinal_ = 0;
    std::vector<native_order::MatchRejectReason> exit_reject_reasons_;
    std::vector<native_order::CancelReason> exit_cancel_reasons_;

    explicit OmittedOffsetTrailExitProbe(int n_ticks) {
        pineforge::source::PineStrategyConfig cfg;
        cfg.initial_capital = 1'000'000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 2;
        cfg.pyramiding = 1;
        configure_pine_strategy(cfg);
        syminfo_mintick_ = kTick;
        set_syminfo_metadata("backtest_fill_limits_assumption",
                             static_cast<double>(n_ticks));
    }
    void poll_exit_terminals() {
        for (const auto& row : native_events(seen_ordinal_)) {
            seen_ordinal_ = std::max(seen_ordinal_, row.ordinal);
            if (!row.command) continue;
            if (const auto* rejected = std::get_if<native_order::MatchRejectedEvent>(&*row.command)) {
                if (rejected->definition && rejected->definition->request.label == "X") {
                    exit_reject_reasons_.push_back(rejected->reason);
                }
            } else if (const auto* cancelled = std::get_if<native_order::CancelledEvent>(&*row.command)) {
                if (cancelled->definition && cancelled->definition->request.label == "X") {
                    exit_cancel_reasons_.push_back(cancelled->reason);
                }
            }
        }
    }
    void on_source_bar(const Bar&) override {
        poll_exit_terminals();
        if (bar_index_ == 0 && position_side_ == PositionSide::FLAT) {
            strategy_entry("S", false, kNaN, kNaN, 1.0);
        } else if (bar_index_ == 1 && position_side_ == PositionSide::SHORT) {
            // Omit trail_offset to exercise the zero-distance stop.
            strategy_exit("X", "S", kNaN, kNaN, 10.0, kNaN);
        }
    }
};

void test_d1_non_entry_limit_keeps_price_protection() {
    std::printf("test_d1_non_entry_limit_keeps_price_protection (D1)\n");
    // Short market entry on bar 0 fills at bar 1 open (100.00 - 2 ticks = 99.98).
    // Bar 1 close submits omitted-offset trail_points = 10 -> activation 99.88.
    // Bar 2 crosses 99.88 on the way from 99.89 to 99.85. The buy stop
    // fills at that pause plus two ticks of slippage, regardless of limit depth.
    const std::vector<Bar> pine_bars = {
        mk_bar(0, 100.00, 100.05, 99.95, 100.00),
        mk_bar(1, 100.00, 100.05, 99.95, 100.00),
        mk_bar(2,  99.89,  99.95, 99.85,  99.90),
        mk_bar(3, 100.00, 100.05, 99.95, 100.00),
    };
    for (int n_ticks : {0, 1}) {
        OmittedOffsetTrailExitProbe host(n_ticks);
        host.run(pine_bars.data(), static_cast<int>(pine_bars.size()));
        CHECK(host.last_run_status() == 0);
        // expectation corrected: 0 trades -> 1, because rule 2 gives the new stop another round at its start.
        CHECK(host.trade_count() == 1);
        if (host.trade_count() == 1) {
            CHECK(host.get_trade(0).exit_bar_index == 2);
            CHECK(near(host.get_trade(0).exit_price, 99.90));
        }
        // expectation corrected: -1 -> 0, because rule 13 fills the buy stop for the whole short.
        CHECK(near(host.live_position_size(), 0.0));
        CHECK(host.exit_cancel_reasons_.empty());
        // expectation corrected: InvalidTerms -> no rejection, because by rule 12b a missing offset works like zero.
        CHECK(host.exit_reject_reasons_.empty());
    }

    // Bare kernel companion: N = 1, slippage = 2, buy limit at L = 99.90 with
    // ignore_penetration = true (fill_through = false), bar 1 opens 1 tick
    // inside L at 99.89. Only fill_through adds two ticks to book 99.91.
    const std::vector<Bar> bare_bars = {
        away_bar(0, 101.00),
        mk_bar(1, 99.89, 99.95, 99.85, 99.90),
    };
    {
        BareLimitHost capped;
        capped.units_ = 1.0;
        capped.limit_ = 99.90;
        capped.fill_through_ = false;
        capped.ignore_penetration_ = true;
        CHECK(capped.configure_native(make_bare_spec("d1-bare-capped", 1u, 2u)).status
              == NativeSetupStatus::Applied);
        capped.run(bare_bars.data(), static_cast<int>(bare_bars.size()));
        CHECK(capped.native_state().kind == NativeLifecycleKind::Completed);
        const auto pos = capped.physical_position();
        CHECK(pos.lot_count == 1u);
        CHECK(near(pos.signed_units, 1.0));
        // derived from rule 13: limits have no slippage.
        // expectation corrected: 99.90 -> 99.89, because the open is better than the limit.
        CHECK(near(pos.average_price, 99.89));
    }
    {
        BareLimitHost uncapped;
        uncapped.units_ = 1.0;
        uncapped.limit_ = 99.90;
        uncapped.fill_through_ = true;
        uncapped.ignore_penetration_ = false;
        CHECK(uncapped.configure_native(make_bare_spec("d1-bare-uncapped", 1u, 2u)).status
              == NativeSetupStatus::Applied);
        uncapped.run(bare_bars.data(), static_cast<int>(bare_bars.size()));
        CHECK(uncapped.native_state().kind == NativeLifecycleKind::Completed);
        const auto pos = uncapped.physical_position();
        CHECK(pos.lot_count == 1u);
        CHECK(near(pos.signed_units, 1.0));
        CHECK(near(pos.average_price, 99.91));
    }
}

class PerEntryTieProbe : public pineforge::source::PineStrategyHost {
public:
    bool two_open_longs_;
    PerEntryTieProbe(int n_ticks, int pyramiding, bool two_open_longs)
        : two_open_longs_(two_open_longs) {
        pineforge::source::PineStrategyConfig cfg;
        cfg.initial_capital = 1'000'000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        cfg.pyramiding = pyramiding;
        configure_pine_strategy(cfg);
        syminfo_mintick_ = kTick;
        set_syminfo_metadata("backtest_fill_limits_assumption",
                             static_cast<double>(n_ticks));
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("E1", true, kNaN, kNaN, 1.0);
        } else if (!two_open_longs_ && bar_index_ == 1 && position_side_ == PositionSide::LONG) {
            // Global relative exit (profit = 100 ticks -> 101.00, loss = 200 ticks -> 98.00)
            // followed by a later buy-stop add so order_per_entry_point_ties() reorders
            // and round-trips the live profit leg through exit_scratch_versions_production.
            strategy_exit("X", "", kNaN, kNaN, kNaN, kNaN, kNaN, 100.0, "", kNaN, "",
                          100.0, 200.0);
            strategy_entry("E2", true, kNaN, 105.00, 1.0);
        } else if (two_open_longs_ && bar_index_ == 1) {
            strategy_entry("E2", true, kNaN, kNaN, 1.0);
        } else if (two_open_longs_ && bar_index_ == 2 && position_side_ == PositionSide::LONG) {
            strategy_exit("X", "", kNaN, kNaN, kNaN, kNaN, kNaN, 100.0, "", kNaN, "",
                          100.0, 200.0);
            strategy_entry("E3", true, kNaN, 105.00, 1.0);
        }
    }
};

void test_d6_ignore_penetration_round_trip() {
    std::printf("test_d6_ignore_penetration_round_trip (D6)\n");
    // Derived from rule 13. The 2026-12-02 reading covers absolute limits only.
    // 1a. N = 1, pyramiding 2: long E1 + global strategy.exit(profit=100, loss=200)
    // + later buy-stop add E2; bar 2 touches 101.00 (k = 0 < N = 1).
    // Only N = 0 fills the profit leg on bar 2 at 101.00.
    {
        const std::vector<Bar> bars = {
            mk_bar(0, 100.00, 100.05,  99.95, 100.00),
            mk_bar(1, 100.00, 100.05,  99.95, 100.00),
            mk_bar(2, 100.00, 101.00,  99.95, 100.00),
            mk_bar(3, 100.00, 100.05,  99.95, 100.00),
        };
        PerEntryTieProbe main_n0(0, 2, false);
        main_n0.run(bars.data(), static_cast<int>(bars.size()));
        PerEntryTieProbe fix_n1(1, 2, false);
        fix_n1.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(main_n0.last_run_status() == 0);
        CHECK(fix_n1.last_run_status() == 0);
        CHECK(main_n0.trade_count() == 1);
        CHECK(fix_n1.trade_count() == 0);
        if (main_n0.trade_count() == 1) {
            CHECK(main_n0.get_trade(0).exit_bar_index == 2);
            CHECK(near(main_n0.get_trade(0).exit_price, 101.00));
        }
        CHECK(near(main_n0.live_position_size(), 0.0));
        CHECK(near(fix_n1.live_position_size(), 1.0));
    }
    // 1b. N = 1, pyramiding 3: two open longs (E1 @ 100.00, E2 @ 100.50) + global
    // strategy.exit(profit=100, loss=200) creating per-entry legs + later buy-stop
    // add E3; bar 3 touches E1's profit leg 101.00 (k = 0 < N = 1).
    // Only N = 0 fills E1's profit leg on bar 3 at 101.00.
    {
        const std::vector<Bar> bars = {
            mk_bar(0, 100.00, 100.05,  99.95, 100.00),
            mk_bar(1, 100.00, 100.05,  99.95, 100.00),
            mk_bar(2, 100.50, 100.55, 100.45, 100.50),
            mk_bar(3, 100.50, 101.00, 100.45, 100.50),
            mk_bar(4, 100.50, 100.55, 100.45, 100.50),
        };
        PerEntryTieProbe main_n0(0, 3, true);
        main_n0.run(bars.data(), static_cast<int>(bars.size()));
        PerEntryTieProbe fix_n1(1, 3, true);
        fix_n1.run(bars.data(), static_cast<int>(bars.size()));
        CHECK(main_n0.last_run_status() == 0);
        CHECK(fix_n1.last_run_status() == 0);
        CHECK(main_n0.trade_count() == 1);
        CHECK(fix_n1.trade_count() == 0);
        if (main_n0.trade_count() == 1) {
            CHECK(main_n0.get_trade(0).exit_bar_index == 3);
            CHECK(near(main_n0.get_trade(0).exit_price, 101.00));
        }
        CHECK(near(main_n0.live_position_size(), 1.0));
        CHECK(near(fix_n1.live_position_size(), 2.0));
    }
    // 2. exit_payload_codec.inc: freeze_request must emit Limit::ignore_penetration.
    {
        using pineforge::detail::CommandScratchStore;
        using pineforge::detail::FixedMemoryScratchBacking;
        using pineforge::detail::PayloadType;
        using pineforge::detail::ScratchField;
        using pineforge::detail::ScratchHandle;
        using pineforge::detail::ScratchOpenMode;
        using pineforge::detail::ScratchRecordInfo;
        using pineforge::detail::ScratchSpanSource;
        using pineforge::detail::ScratchStatus;

        const auto decode_le64 = [](const std::byte* p) -> std::uint64_t {
            std::uint64_t w = 0;
            for (unsigned i = 0; i < 8u; ++i) {
                w |= static_cast<std::uint64_t>(std::to_integer<unsigned char>(p[i])) << (i * 8u);
            }
            return w;
        };
        std::vector<std::byte> storage(1024u * 1024u);
        FixedMemoryScratchBacking backing({storage.data(), storage.size()}, 512u);
        CommandScratchStore store(
            {4u, 512u, 1u, 1u, pineforge::source::detail::exit_payload_key_order(),
             ScratchOpenMode::create_empty},
            &backing);
        CHECK(store.status() == ScratchStatus::ok);
        pineforge::source::detail::ExitScratchContext ctx{store, {"d6-payload", 1}};

        for (bool flag : {true, false}) {
            const std::uint64_t scope = flag ? 1u : 2u;
            native_order::Request req;
            req.intent = native_order::Transact{-1.0};
            req.label = "X";
            req.trigger = native_order::Limit{101.00, false, flag};
            ScratchHandle version = 0;
            CHECK(pineforge::source::detail::freeze_request(ctx, scope, req, version)
                  == ScratchStatus::ok);

            ScratchRecordInfo root_info{};
            CHECK(store.point(version, root_info) == ScratchStatus::ok);
            CHECK(root_info.value_bytes == 24u);
            std::array<std::byte, 24> root_bytes{};
            CHECK(store.read(version, ScratchField::value, 0,
                             {root_bytes.data(), root_bytes.size()}) == ScratchStatus::ok);
            const std::uint64_t field_count = decode_le64(root_bytes.data() + 16);
            CHECK(field_count > 0u);

            const std::array<std::uint64_t, 4> first_probe_words{
                scope, pineforge::detail::payload_field_kind, 0u, 0u};
            ScratchSpanSource first_probe(
                {reinterpret_cast<const std::byte*>(first_probe_words.data()),
                 sizeof(first_probe_words)});
            ScratchHandle first_handle = 0;
            CHECK(store.lower_bound(first_probe, first_handle) == ScratchStatus::ok);
            std::array<std::uint64_t, 4> first_key{};
            CHECK(store.read(first_handle, ScratchField::key, 0,
                             {reinterpret_cast<std::byte*>(first_key.data()),
                              sizeof(first_key)}) == ScratchStatus::ok);
            CHECK(first_key[0] == scope
                  && first_key[1] == pineforge::detail::payload_field_kind);
            const std::uint64_t field_ver = first_key[2];

            bool found_ignore = false;
            std::uint64_t ignore_word = 2u;
            for (std::uint64_t i = 0; i < field_count; ++i) {
                const std::array<std::uint64_t, 4> key_words{
                    scope, pineforge::detail::payload_field_kind, field_ver, i};
                ScratchSpanSource probe(
                    {reinterpret_cast<const std::byte*>(key_words.data()), sizeof(key_words)});
                ScratchHandle h = 0;
                if (store.lower_bound(probe, h) != ScratchStatus::ok) break;
                ScratchRecordInfo info{};
                if (store.point(h, info) != ScratchStatus::ok || info.value_bytes < 16u) continue;
                std::vector<std::byte> raw(static_cast<std::size_t>(info.value_bytes));
                if (store.read(h, ScratchField::value, 0, {raw.data(), raw.size()})
                    != ScratchStatus::ok) {
                    continue;
                }
                const std::uint64_t type = decode_le64(raw.data());
                const std::uint64_t name_len = decode_le64(raw.data() + 8);
                if (16u + name_len > raw.size()) continue;
                const std::string name(reinterpret_cast<const char*>(raw.data() + 16),
                                       static_cast<std::size_t>(name_len));
                if (name == "ignore_penetration") {
                    CHECK(type == static_cast<std::uint64_t>(PayloadType::boolean));
                    CHECK(raw.size() == 16u + static_cast<std::size_t>(name_len) + 8u);
                    if (raw.size() == 16u + static_cast<std::size_t>(name_len) + 8u) {
                        ignore_word = decode_le64(raw.data() + 16 + name_len);
                    }
                    found_ignore = true;
                }
            }
            CHECK(found_ignore);
            CHECK(ignore_word == (flag ? 1u : 0u));
        }
    }
    // 3. native_journal_codec.cpp: encode/decode must preserve Limit::ignore_penetration.
    {
        std::array<std::byte, 512> page{};
        for (bool flag : {true, false}) {
            native_order::Request req;
            req.intent = native_order::Transact{-1.0};
            req.label = "X";
            req.trigger = native_order::Limit{101.00, false, flag};
            const native_order::CommandEvent original{native_order::RejectedEvent{
                1u, req, native_order::RequestRejectReason::InvalidTrigger,
                native_order::CommandSurface::General}};
            auto encoded = native_order::encode_journal_record(original);
            native_order::CommandEvent decoded;
            CHECK(native_order::decode_journal_record(
                      encoded, {page.data(), page.size()}, decoded)
                  == pineforge::detail::ScratchStatus::ok);
            const auto* rej = std::get_if<native_order::RejectedEvent>(&decoded);
            CHECK(rej != nullptr);
            if (rej) {
                const auto* lim = std::get_if<native_order::Limit>(&rej->request.trigger);
                CHECK(lim != nullptr);
                if (lim) {
                    CHECK(near(lim->price, 101.00));
                    CHECK(!lim->fill_through);
                    CHECK(lim->ignore_penetration == flag);
                }
            }
        }
    }
}

template<class Fn>
std::string capture_stderr(Fn&& fn) {
    std::fflush(stderr);
    int fds[2] = {-1, -1};
    if (::pipe(fds) != 0) return {};
    const int saved = ::dup(STDERR_FILENO);
    if (saved < 0) {
        ::close(fds[0]);
        ::close(fds[1]);
        return {};
    }
    ::dup2(fds[1], STDERR_FILENO);
    ::close(fds[1]);
    try {
        fn();
    } catch (...) {
        std::fflush(stderr);
        ::dup2(saved, STDERR_FILENO);
        ::close(saved);
        ::close(fds[0]);
        throw;
    }
    std::fflush(stderr);
    ::dup2(saved, STDERR_FILENO);
    ::close(saved);
    std::string out;
    char buf[512];
    for (;;) {
        const ssize_t n = ::read(fds[0], buf, sizeof(buf));
        if (n <= 0) break;
        out.append(buf, static_cast<std::size_t>(n));
    }
    ::close(fds[0]);
    return out;
}

std::size_t count_occurrences(const std::string& haystack, const std::string& needle) {
    if (needle.empty()) return 0u;
    std::size_t count = 0u;
    std::size_t pos = 0u;
    while ((pos = haystack.find(needle, pos)) != std::string::npos) {
        ++count;
        pos += needle.size();
    }
    return count;
}

class TwoOffGridEntryLimitsProbe : public pineforge::source::PineStrategyHost {
public:
    explicit TwoOffGridEntryLimitsProbe(int n_ticks) {
        pineforge::source::PineStrategyConfig cfg;
        cfg.initial_capital = 1'000'000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        cfg.pyramiding = 2;
        configure_pine_strategy(cfg);
        syminfo_mintick_ = kTick;
        set_syminfo_metadata("backtest_fill_limits_assumption",
                             static_cast<double>(n_ticks));
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("OG1", true, 2357.296, kNaN, 1.0);
            strategy_entry("OG2", true, 2357.286, kNaN, 1.0);
        }
        if (bar_index_ == 2 && position_side_ != PositionSide::FLAT) {
            strategy_close_all();
        }
    }
};

void test_d7_off_grid_entry_limit_warns_once_per_run() {
    std::printf("test_d7_off_grid_entry_limit_warns_once_per_run (D7)\n");
    const std::vector<Bar> bars = {
        away_bar(0, 2359.00),
        mk_bar(1, 2359.00, 2359.10, 2357.276, 2359.00),
        away_bar(2, 2359.00),
        away_bar(3, 2359.00),
    };
    const std::string expected =
        "pineforge: warning: backtest_fill_limits_assumption=1 ignored for "
        "off-grid strategy.entry limit (using touch fill)";
    // Only the first rounded limit is crossed by a tick.
    {
        TwoOffGridEntryLimitsProbe host(1);
        const std::string err = capture_stderr([&] {
            host.run(bars.data(), static_cast<int>(bars.size()));
        });
        CHECK(host.last_run_status() == 0);
        CHECK(host.trade_count() == 1);
        CHECK(count_occurrences(err, expected) == 0u);
    }
    // A fresh run of the same two orders also emits no warning.
    {
        TwoOffGridEntryLimitsProbe host(1);
        const std::string err = capture_stderr([&] {
            host.run(bars.data(), static_cast<int>(bars.size()));
        });
        CHECK(host.last_run_status() == 0);
        CHECK(host.trade_count() == 1);
        CHECK(count_occurrences(err, expected) == 0u);
    }
    // Control at N = 0: no off-grid penetration warning.
    {
        TwoOffGridEntryLimitsProbe host(0);
        const std::string err = capture_stderr([&] {
            host.run(bars.data(), static_cast<int>(bars.size()));
        });
        CHECK(host.last_run_status() == 0);
        CHECK(host.trade_count() == 2);
        CHECK(count_occurrences(err, "off-grid strategy.entry limit") == 0u);
    }
    // Control on-grid entry limit at N = 1: no off-grid warning.
    {
        LimitPenetrationProbe host(1, true, 2357.29, kNaN, 2);
        const std::string err = capture_stderr([&] {
            host.run(bars.data(), static_cast<int>(bars.size()));
        });
        CHECK(host.last_run_status() == 0);
        CHECK(count_occurrences(err, "off-grid strategy.entry limit") == 0u);
    }
}

class TwoPathPenetrationProbe : public pineforge::source::PineStrategyHost {
public:
    double limit_;
    double stop_;
    double extra_limit_;
    double extra_stop_;
    int close_signal_bar_;

    TwoPathPenetrationProbe(int n_ticks, double limit, double stop,
                            double extra_limit, double extra_stop,
                            int close_signal_bar)
        : limit_(limit),
          stop_(stop),
          extra_limit_(extra_limit),
          extra_stop_(extra_stop),
          close_signal_bar_(close_signal_bar) {
        pineforge::source::PineStrategyConfig cfg;
        cfg.initial_capital = 1'000'000.0;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1.0;
        cfg.commission_value = 0.0;
        cfg.slippage = 0;
        cfg.pyramiding = 2;
        configure_pine_strategy(cfg);
        syminfo_mintick_ = kTick;
        set_syminfo_metadata("backtest_fill_limits_assumption",
                             static_cast<double>(n_ticks));
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) {
            strategy_entry("E1", true, limit_, stop_, 1.0);
            strategy_entry("E2", true, extra_limit_, extra_stop_, 1.0);
        }
        if (bar_index_ == close_signal_bar_ && position_side_ != PositionSide::FLAT) {
            strategy_close("E1");
        }
    }
};

void test_intrabar_and_stop_limit_penetration_warnings() {
    std::printf("test_intrabar_and_stop_limit_penetration_warnings (#1174)\n");
    const double limit = 2357.29;
    const double away = limit + 2.0;
    const std::string expected_intrabar =
        "pineforge: warning: backtest_fill_limits_assumption=3 is not applied "
        "on the intrabar path (using touch fill)";
    const std::string expected_stop_limit =
        "pineforge: warning: backtest_fill_limits_assumption=3 is not applied "
        "on the stop-limit path (using touch fill)";

    const std::vector<Bar> mag_bars = {
        away_bar(0, away, k1m),
        away_bar(1, away, k1m),
        probe_bar(2, away, limit, true, 0, k1m),
        away_bar(3, away, k1m),
        away_bar(4, away, k1m),
        away_bar(5, away, k1m),
    };

    const double stop = 2358.00;
    const std::vector<Bar> sl_bars = {
        mk_bar(0, 2356.00, 2356.50, 2355.50, 2356.00),
        mk_bar(1, 2356.00, 2358.50, 2356.00, 2358.20),
        mk_bar(2, 2358.20, 2358.50, limit,   2358.00),
        mk_bar(3, 2358.00, 2358.40, 2357.80, 2358.00),
        mk_bar(4, 2358.00, 2358.40, 2357.80, 2358.00),
    };

    // (c) Setting at 0 on both paths: no warning, and capture baseline fills.
    double mag_n0_price = kNaN;
    {
        TwoPathPenetrationProbe host(0, limit, kNaN, 2355.00, kNaN, 1);
        const std::string err = capture_stderr([&] {
            host.run(mag_bars.data(), static_cast<int>(mag_bars.size()),
                     "1", "2", true, 4, MagnifierDistribution::ENDPOINTS);
        });
        CHECK(host.last_run_status() == 0);
        CHECK(host.trade_count() == 1);
        if (host.trade_count() == 1) {
            CHECK(host.get_trade(0).entry_bar_index == 1);
            mag_n0_price = host.get_trade(0).entry_price;
            CHECK(near(mag_n0_price, limit));
        }
        CHECK(count_occurrences(err, "intrabar path") == 0u);
        CHECK(count_occurrences(err, "backtest_fill_limits_assumption") == 0u);
    }
    double sl_n0_price = kNaN;
    {
        TwoPathPenetrationProbe host(0, limit, stop, 2359.00, 2360.00, 3);
        const std::string err = capture_stderr([&] {
            host.run(sl_bars.data(), static_cast<int>(sl_bars.size()));
        });
        CHECK(host.last_run_status() == 0);
        CHECK(host.trade_count() == 1);
        if (host.trade_count() == 1) {
            CHECK(host.get_trade(0).entry_bar_index == 2);
            sl_n0_price = host.get_trade(0).entry_price;
            CHECK(near(sl_n0_price, limit));
        }
        CHECK(count_occurrences(err, "stop-limit path") == 0u);
        CHECK(count_occurrences(err, "backtest_fill_limits_assumption") == 0u);
    }

    // The first limit is touched, the second is never reached. Neither
    // gets a fill or a warning that the distance was ignored.
    {
        TwoPathPenetrationProbe host(3, limit, kNaN, 2355.00, kNaN, 1);
        const std::string err = capture_stderr([&] {
            host.run(mag_bars.data(), static_cast<int>(mag_bars.size()),
                     "1", "2", true, 4, MagnifierDistribution::ENDPOINTS);
        });
        CHECK(host.last_run_status() == 0);
        CHECK(host.last_error().empty());
        CHECK(host.trade_count() == 0);
        CHECK(host.live_position_size() == 0.0);
        CHECK(count_occurrences(err, expected_intrabar) == 0u);
        CHECK(count_occurrences(err, "stop-limit path") == 0u);
    }

    // Chart bars alone: the same touch fills only at zero distance.
    {
        const std::vector<Bar> synth_bars = {
            away_bar(0, away),
            probe_bar(1, away, limit, true, 0),
            away_bar(2, away),
            away_bar(3, away),
        };
        LimitPenetrationProbe host_n0(0, true, limit, kNaN, 1);
        const std::string err_n0 = capture_stderr([&] {
            host_n0.run(synth_bars.data(), static_cast<int>(synth_bars.size()),
                        "15", "15", true, 4, MagnifierDistribution::ENDPOINTS);
        });
        CHECK(host_n0.last_run_status() == 0);
        CHECK(host_n0.trade_count() == 1);
        if (host_n0.trade_count() == 1) {
            CHECK(host_n0.get_trade(0).entry_bar_index == 1);
            CHECK(host_n0.get_trade(0).entry_price == limit);
        }
        CHECK(count_occurrences(err_n0, "intrabar path") == 0u);

        LimitPenetrationProbe host_n3(3, true, limit, kNaN, 1);
        const std::string err_n3 = capture_stderr([&] {
            host_n3.run(synth_bars.data(), static_cast<int>(synth_bars.size()),
                        "15", "15", true, 4, MagnifierDistribution::ENDPOINTS);
        });
        CHECK(host_n3.last_run_status() == 0);
        CHECK(host_n3.last_error().empty());
        CHECK(host_n3.trade_count() == 0);
        CHECK(host_n3.live_position_size() == 0.0);
        CHECK(count_occurrences(err_n3, expected_intrabar) == 0u);
    }

    // expectation corrected: TradingView applies the setting to the activated stop-limit (TradingView reading, 2026-12-02)
    // At N = 3 the touch leaves both orders unfilled and emits no warning.
    {
        TwoPathPenetrationProbe strategy(3, limit, stop, 2359.00, 2360.00, 3);
        const std::string err = capture_stderr([&] {
            strategy.run(sl_bars.data(), static_cast<int>(sl_bars.size()));
        });
        CHECK(strategy.last_run_status() == 0);
        CHECK(strategy.trade_count() == 0);
        CHECK(near(strategy.live_position_size(), 0.0));
        CHECK(count_occurrences(err, expected_stop_limit) == 0u);
        CHECK(count_occurrences(err, "intrabar path") == 0u);
    }

    // (d) Second run in one process on each path: per-run reset holds.
    {
        TwoPathPenetrationProbe host(3, limit, kNaN, 2355.00, kNaN, 1);
        const std::string err = capture_stderr([&] {
            host.run(mag_bars.data(), static_cast<int>(mag_bars.size()),
                     "1", "2", true, 4, MagnifierDistribution::ENDPOINTS);
        });
        CHECK(host.last_run_status() == 0);
        CHECK(host.last_error().empty());
        CHECK(host.trade_count() == 0);
        CHECK(host.live_position_size() == 0.0);
        CHECK(count_occurrences(err, expected_intrabar) == 0u);
    }
    // expectation corrected: TradingView applies the setting to the activated stop-limit (TradingView reading, 2026-12-02)
    {
        TwoPathPenetrationProbe strategy(3, limit, stop, 2359.00, 2360.00, 3);
        const std::string err = capture_stderr([&] {
            strategy.run(sl_bars.data(), static_cast<int>(sl_bars.size()));
        });
        CHECK(strategy.last_run_status() == 0);
        CHECK(strategy.trade_count() == 0);
        CHECK(near(strategy.live_position_size(), 0.0));
        CHECK(count_occurrences(err, expected_stop_limit) == 0u);
    }

    // Control: magnifier off with non-default samples (inert lower_tf) at N = 3
    // applies penetration and emits neither warning.
    {
        const std::vector<Bar> plain_bars = {
            away_bar(0, away),
            probe_bar(1, away, limit, true, 0),
            probe_bar(2, away, limit, true, 3),
            away_bar(3, away),
            away_bar(4, away),
        };
        LimitPenetrationProbe host(3, true, limit, kNaN, 3);
        const std::string err = capture_stderr([&] {
            host.run(plain_bars.data(), static_cast<int>(plain_bars.size()),
                     "15", "15", false, 8, MagnifierDistribution::ENDPOINTS);
        });
        CHECK(host.last_run_status() == 0);
        CHECK(host.trade_count() == 1);
        if (host.trade_count() == 1) {
            CHECK(host.get_trade(0).entry_bar_index == 2);
            CHECK(near(host.get_trade(0).entry_price, limit));
        }
        CHECK(count_occurrences(err, "intrabar path") == 0u);
        CHECK(count_occurrences(err, "stop-limit path") == 0u);
    }
}
#endif

}  // namespace

int main() {
    test_all_36_read_cells();
    test_boundary_gap_open_through_limit();
    test_boundary_bar_magnifier_on();
    test_boundary_stop_limit_orders();
#ifdef PINEFORGE_HAS_LIMIT_FILL_PENETRATION_V1
    test_generic_kernel_option();
    test_boundary_second_same_level_limit();
    test_quantized_penetration_and_off_grid_level();
    test_boundary_unread_limit_paths();
    test_magnifier_off_nondefault_samples();
    test_f5_intrabar_active_matrix();
    test_negative_and_nonfinite_assumption_clamped();
    test_override_of_the_declared_number();
    test_checked_overflow_at_positive_n();
    test_open_waits_for_depth();
    test_boundary_open_at_exact_limit();
    test_d1_non_entry_limit_keeps_price_protection();
    test_d6_ignore_penetration_round_trip();
    test_d7_off_grid_entry_limit_warns_once_per_run();
    test_intrabar_and_stop_limit_penetration_warnings();
#endif
    std::printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
