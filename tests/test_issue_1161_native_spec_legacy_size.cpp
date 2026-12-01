// Issue #1161: pf_native_run_spec_v1 append-only struct_size compatibility
// for callers built against the earlier prefix before
// limit_fill_penetration_ticks.
#include <pineforge/native_c_api.h>
#include <pineforge/pineforge.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr double kPriceTick = 0.25;
constexpr double kLimitPrice = 100.0;
constexpr double kPriceEps = 1e-12;

constexpr uint32_t kLegacySize =
    static_cast<uint32_t>(offsetof(pf_native_run_spec_v1, limit_fill_penetration_ticks));
constexpr uint32_t kCurrentSize =
    static_cast<uint32_t>(sizeof(pf_native_run_spec_v1));

// Bar 0: places a resting buy limit at P = 100.00 (price tick T = 0.25).
// Bar 1: touches P (L = 100.00, 0 ticks through).
// Bar 2: goes 1 tick through P (L = 99.75).
// Bar 3: goes 2 ticks through P (L = 99.50); on_bar submits flatten at close.
// Bar 4: flatten executes at open (O = 102.00).
const pf_bar_t kBars[] = {
    {102.00, 102.50, 101.50, 102.00, 10.0,       0},
    {101.00, 101.50, 100.00, 101.00, 10.0,  300000},
    {101.00, 101.50,  99.75, 101.00, 10.0,  600000},
    {101.00, 101.50,  99.50, 101.00, 10.0,  900000},
    {102.00, 102.50, 101.50, 102.00, 10.0, 1200000},
};
constexpr int kBarCount = static_cast<int>(sizeof(kBars) / sizeof(kBars[0]));

struct CallbackState {
    pf_strategy_t handle = nullptr;
    int bars = 0;
    int submit_failures = 0;
    int last_submit_rc = PF_NATIVE_OK;
    uint32_t last_submit_reject = 0;
};

struct HandleGuard {
    pf_strategy_t handle = nullptr;
    ~HandleGuard() {
        strategy_native_host_free(handle);
    }
};

struct TradeSummary {
    int64_t entry_time = 0;
    int64_t exit_time = 0;
    double entry_price = 0.0;
    double exit_price = 0.0;
    double qty = 0.0;
    int is_long = 0;
    int32_t entry_bar_index = -1;
    int32_t exit_bar_index = -1;
};

struct RunResult {
    int configure_rc = -1;
    int run_rc = PF_NATIVE_E_RUN_FAILED;
    int submit_failures = 0;
    int last_submit_rc = PF_NATIVE_OK;
    uint32_t last_submit_reject = 0;
    int total_trades = 0;
    int trades_len = 0;
    std::vector<TradeSummary> trades;
    std::string last_error;
};

}  // namespace

extern "C" {

static int on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    CallbackState* state = static_cast<CallbackState*>(user);
    (void)bar;
    (void)at;

    ++state->bars;
    if (state->bars != 1 && state->bars != 4) return 0;

    pf_native_request_v1 request;
    std::memset(&request, 0, sizeof(request));
    request.struct_size = static_cast<uint32_t>(sizeof(request));
    request.version = PF_NATIVE_API_VERSION;
    if (state->bars == 1) {
        request.intent = PF_NATIVE_INTENT_TRANSACT;
        request.intent_value = 1.0;
        request.trigger = PF_NATIVE_TRIGGER_LIMIT;
        request.anchor = PF_NATIVE_ANCHOR_ABSOLUTE;
        request.p1 = kLimitPrice;
        request.fill_through = 0;
        request.label = "buy-limit";
    } else {
        request.intent = PF_NATIVE_INTENT_FLATTEN;
        request.trigger = PF_NATIVE_TRIGGER_MARKET;
        request.label = "flat";
    }

    uint32_t reject = 0;
    const int rc = strategy_native_submit_v1(state->handle, &request, nullptr, &reject);
    if (rc != PF_NATIVE_OK) {
        ++state->submit_failures;
        state->last_submit_rc = rc;
        state->last_submit_reject = reject;
    }
    return 0;
}

}  // extern "C"

namespace {

pf_native_callbacks_v1 make_callbacks(CallbackState* state) {
    pf_native_callbacks_v1 callbacks;
    std::memset(&callbacks, 0, sizeof(callbacks));
    callbacks.struct_size = static_cast<uint32_t>(sizeof(callbacks));
    callbacks.version = PF_NATIVE_API_VERSION;
    callbacks.user = state;
    callbacks.on_bar = on_bar;
    return callbacks;
}

pf_native_run_spec_v1 make_spec(uint32_t struct_size, uint32_t penetration_ticks) {
    pf_native_run_spec_v1 spec;
    std::memset(&spec, 0, sizeof(spec));
    spec.struct_size = struct_size;
    spec.session_key = "issue-1161-native-spec-legacy-size";
    spec.run_number = 1;
    spec.input_tf = "5";
    spec.script_tf = "5";
    spec.ticker = "MOCK";
    spec.tickerid = "TEST:MOCK";
    spec.type = "crypto";
    spec.currency = "USDT";
    spec.basecurrency = "ETH";
    spec.description = "";
    spec.volumetype = "";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.chart_timezone = "";
    spec.initial_capital = 10000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = kPriceTick;
    spec.slippage_ticks = 0;
    spec.fee_kind = PF_NATIVE_FEE_PERCENT;
    spec.fee_value = 0.0;
    spec.optional_mask = 0;
    spec.close_execution = PF_NATIVE_CLOSE_EXECUTION_NEXT_ELIGIBLE_POINT;
    spec.allowed_open_directions = PF_NATIVE_OPEN_DIRECTIONS_BOTH;
    spec.limit_fill_penetration_ticks = penetration_ticks;
    return spec;
}

bool approx_eq(double a, double b) {
    return std::fabs(a - b) <= kPriceEps;
}

bool runs_equal(const RunResult& a, const RunResult& b) {
    if (a.total_trades != b.total_trades) return false;
    if (a.trades_len != b.trades_len) return false;
    if (a.trades.size() != b.trades.size()) return false;
    for (std::size_t i = 0; i < a.trades.size(); ++i) {
        const TradeSummary& ta = a.trades[i];
        const TradeSummary& tb = b.trades[i];
        if (ta.is_long != tb.is_long) return false;
        if (ta.entry_bar_index != tb.entry_bar_index) return false;
        if (ta.exit_bar_index != tb.exit_bar_index) return false;
        if (ta.entry_time != tb.entry_time) return false;
        if (ta.exit_time != tb.exit_time) return false;
        if (!approx_eq(ta.qty, tb.qty)) return false;
        if (!approx_eq(ta.entry_price, tb.entry_price)) return false;
        if (!approx_eq(ta.exit_price, tb.exit_price)) return false;
    }
    return true;
}

std::string safe_last_error(pf_strategy_t handle) {
    const char* err = handle ? strategy_get_last_error(handle) : nullptr;
    return err ? std::string(err) : std::string();
}

void execute_configured(CallbackState& state, RunResult& out) {
    pf_report_t report;
    std::memset(&report, 0, sizeof(report));

    out.run_rc = strategy_native_run_v1(state.handle, kBars, kBarCount, &report);
    out.submit_failures = state.submit_failures;
    out.last_submit_rc = state.last_submit_rc;
    out.last_submit_reject = state.last_submit_reject;

    if (out.run_rc == PF_NATIVE_OK) {
        out.total_trades = report.total_trades;
        out.trades_len = report.trades_len;
        if (report.trades != nullptr && report.trades_len > 0) {
            out.trades.reserve(static_cast<std::size_t>(report.trades_len));
            for (int i = 0; i < report.trades_len; ++i) {
                const pf_trade_t& src = report.trades[i];
                TradeSummary dst;
                dst.entry_time = src.entry_time;
                dst.exit_time = src.exit_time;
                dst.entry_price = src.entry_price;
                dst.exit_price = src.exit_price;
                dst.qty = src.qty;
                dst.is_long = src.is_long;
                dst.entry_bar_index = src.entry_bar_index;
                dst.exit_bar_index = src.exit_bar_index;
                out.trades.push_back(dst);
            }
        }
    } else {
        out.last_error = safe_last_error(state.handle);
    }

    strategy_native_report_free_v1(&report);
}

enum class ConfigurePath { Base, Ext, ExtResult };

int configure_spec(pf_strategy_t handle, const pf_native_run_spec_v1& spec, ConfigurePath path) {
    if (path == ConfigurePath::Base) return strategy_configure_native_v1(handle, &spec);

    pf_native_run_spec_ext_v1 ext{};
    ext.struct_size = PF_NATIVE_RUN_SPEC_EXT_V1_BASE_SIZE;
    ext.version = PF_NATIVE_API_VERSION;
    if (path == ConfigurePath::Ext) return strategy_configure_native_ext_v1(handle, &spec, &ext);

    uint32_t error = 0;
    uint32_t field = 0;
    return strategy_configure_native_ext_result_v1(handle, &spec, &ext, &error, &field);
}

RunResult run_spec(uint32_t struct_size, uint32_t penetration_ticks,
                   ConfigurePath path = ConfigurePath::Base) {
    RunResult out;
    CallbackState state;
    const pf_native_callbacks_v1 callbacks = make_callbacks(&state);
    state.handle = strategy_native_host_create_v1(&callbacks);
    HandleGuard guard{state.handle};
    if (!state.handle) {
        out.last_error = "strategy_native_host_create_v1 returned null";
        return out;
    }

    const pf_native_run_spec_v1 spec = make_spec(struct_size, penetration_ticks);
    out.configure_rc = configure_spec(state.handle, spec, path);
    if (out.configure_rc != 0) {
        out.last_error = safe_last_error(state.handle);
        return out;
    }

    execute_configured(state, out);
    return out;
}

bool row_r1() {
    const RunResult baseline = run_spec(kCurrentSize, 0);
    if (baseline.configure_rc != 0) {
        std::printf("r1: FAIL baseline configure returned %d (%s)\n",
                    baseline.configure_rc, baseline.last_error.c_str());
        return false;
    }
    if (baseline.run_rc != PF_NATIVE_OK || baseline.submit_failures != 0) {
        std::printf("r1: FAIL baseline run_rc=%d submit_failures=%d (rc=%d reject=%u %s)\n",
                    baseline.run_rc, baseline.submit_failures, baseline.last_submit_rc,
                    static_cast<unsigned>(baseline.last_submit_reject),
                    baseline.last_error.c_str());
        return false;
    }
    if (baseline.total_trades != 1 || baseline.trades_len != 1 || baseline.trades.size() != 1) {
        std::printf("r1: FAIL baseline expected 1 trade, got total=%d len=%d\n",
                    baseline.total_trades, baseline.trades_len);
        return false;
    }
    const TradeSummary& base_trade = baseline.trades[0];
    if (base_trade.entry_bar_index != 1 || base_trade.entry_time != kBars[1].timestamp
        || !approx_eq(base_trade.entry_price, kLimitPrice)) {
        std::printf("r1: FAIL baseline expected touch fill bar=1 time=%lld price=%.2f, "
                    "got bar=%d time=%lld price=%.4f\n",
                    static_cast<long long>(kBars[1].timestamp), kLimitPrice,
                    static_cast<int>(base_trade.entry_bar_index),
                    static_cast<long long>(base_trade.entry_time),
                    base_trade.entry_price);
        return false;
    }

    const RunResult control = run_spec(kCurrentSize, 2);
    if (control.configure_rc != 0) {
        std::printf("r1: FAIL control configure returned %d (%s)\n",
                    control.configure_rc, control.last_error.c_str());
        return false;
    }
    if (control.run_rc != PF_NATIVE_OK || control.submit_failures != 0) {
        std::printf("r1: FAIL control run_rc=%d submit_failures=%d (rc=%d reject=%u %s)\n",
                    control.run_rc, control.submit_failures, control.last_submit_rc,
                    static_cast<unsigned>(control.last_submit_reject),
                    control.last_error.c_str());
        return false;
    }
    if (control.total_trades != 1 || control.trades_len != 1 || control.trades.size() != 1) {
        std::printf("r1: FAIL control expected 1 trade, got total=%d len=%d\n",
                    control.total_trades, control.trades_len);
        return false;
    }
    const TradeSummary& ctrl_trade = control.trades[0];
    if (ctrl_trade.entry_bar_index != 3 || ctrl_trade.entry_time != kBars[3].timestamp
        || !approx_eq(ctrl_trade.entry_price, kLimitPrice)) {
        std::printf("r1: FAIL control expected two-tick fill bar=3 time=%lld price=%.2f, "
                    "got bar=%d time=%lld price=%.4f\n",
                    static_cast<long long>(kBars[3].timestamp), kLimitPrice,
                    static_cast<int>(ctrl_trade.entry_bar_index),
                    static_cast<long long>(ctrl_trade.entry_time),
                    ctrl_trade.entry_price);
        return false;
    }
    if (runs_equal(baseline, control)) {
        std::printf("r1: FAIL control run did not differ from baseline\n");
        return false;
    }

    CallbackState legacy_state;
    const pf_native_callbacks_v1 callbacks = make_callbacks(&legacy_state);
    legacy_state.handle = strategy_native_host_create_v1(&callbacks);
    HandleGuard legacy_guard{legacy_state.handle};
    if (!legacy_state.handle) {
        std::printf("r1: FAIL strategy_native_host_create_v1 returned null\n");
        return false;
    }

    const pf_native_run_spec_v1 legacy_spec = make_spec(kLegacySize, 2);
    const int legacy_cfg_rc = strategy_configure_native_v1(legacy_state.handle, &legacy_spec);
    if (legacy_cfg_rc != 0) {
        std::printf("r1: FAIL legacy struct_size=%u configure returned %d (%s)\n",
                    static_cast<unsigned>(kLegacySize), legacy_cfg_rc,
                    safe_last_error(legacy_state.handle).c_str());
        return false;
    }

    RunResult legacy_run;
    legacy_run.configure_rc = legacy_cfg_rc;
    execute_configured(legacy_state, legacy_run);
    if (legacy_run.run_rc != PF_NATIVE_OK || legacy_run.submit_failures != 0) {
        std::printf("r1: FAIL legacy run_rc=%d submit_failures=%d (rc=%d reject=%u %s)\n",
                    legacy_run.run_rc, legacy_run.submit_failures, legacy_run.last_submit_rc,
                    static_cast<unsigned>(legacy_run.last_submit_reject),
                    legacy_run.last_error.c_str());
        return false;
    }
    if (!runs_equal(legacy_run, baseline)) {
        std::printf("r1: FAIL legacy run differed from full-size field-0 run "
                    "(legacy total=%d, baseline total=%d)\n",
                    legacy_run.total_trades, baseline.total_trades);
        return false;
    }

    std::printf("r1: OK\n");
    return true;
}

bool row_r2() {
    const RunResult baseline = run_spec(kCurrentSize, 0);
    if (baseline.configure_rc != 0 || baseline.run_rc != PF_NATIVE_OK
        || baseline.submit_failures != 0 || baseline.total_trades != 1
        || baseline.trades_len != 1 || baseline.trades.size() != 1) {
        std::printf("r2: FAIL baseline setup cfg=%d run=%d submits_failed=%d trades=%d (%s)\n",
                    baseline.configure_rc, baseline.run_rc, baseline.submit_failures,
                    baseline.total_trades, baseline.last_error.c_str());
        return false;
    }

    struct BadSizeCase {
        const char* name;
        uint32_t bad_size;
    };
    const BadSizeCase kBadCases[] = {
        {"full+8", kCurrentSize + 8u},
        {"legacy+4", kLegacySize + 4u},
    };

    for (const BadSizeCase& c : kBadCases) {
        CallbackState state;
        const pf_native_callbacks_v1 callbacks = make_callbacks(&state);
        state.handle = strategy_native_host_create_v1(&callbacks);
        HandleGuard guard{state.handle};
        if (!state.handle) {
            std::printf("r2: FAIL %s strategy_native_host_create_v1 returned null\n", c.name);
            return false;
        }

        const pf_native_run_spec_v1 bad_spec = make_spec(c.bad_size, 2);
        const int bad_rc = strategy_configure_native_v1(state.handle, &bad_spec);
        if (bad_rc != -1) {
            std::printf("r2: FAIL %s struct_size=%u expected configure=-1, got %d\n",
                        c.name, static_cast<unsigned>(c.bad_size), bad_rc);
            return false;
        }

        const pf_native_run_spec_v1 good_spec = make_spec(kCurrentSize, 0);
        const int good_rc = strategy_configure_native_v1(state.handle, &good_spec);
        if (good_rc != 0) {
            std::printf("r2: FAIL %s follow-up configure returned %d (%s)\n",
                        c.name, good_rc, safe_last_error(state.handle).c_str());
            return false;
        }

        RunResult after_refusal;
        after_refusal.configure_rc = good_rc;
        execute_configured(state, after_refusal);
        if (after_refusal.run_rc != PF_NATIVE_OK || after_refusal.submit_failures != 0) {
            std::printf("r2: FAIL %s follow-up run_rc=%d submit_failures=%d (rc=%d reject=%u %s)\n",
                        c.name, after_refusal.run_rc, after_refusal.submit_failures,
                        after_refusal.last_submit_rc,
                        static_cast<unsigned>(after_refusal.last_submit_reject),
                        after_refusal.last_error.c_str());
            return false;
        }
        if (!runs_equal(after_refusal, baseline)) {
            std::printf("r2: FAIL %s follow-up run differed from baseline "
                        "(got total=%d, baseline total=%d)\n",
                        c.name, after_refusal.total_trades, baseline.total_trades);
            return false;
        }
    }

    std::printf("r2: OK\n");
    return true;
}

bool check_ext_run(const char* row, const char* entry, const char* case_name,
                   const RunResult& expected, const RunResult& actual) {
    const auto has_one_trade = [](const RunResult& run) {
        return run.configure_rc == PF_NATIVE_OK && run.run_rc == PF_NATIVE_OK
            && run.submit_failures == 0 && run.total_trades == 1 && run.trades_len == 1
            && run.trades.size() == 1;
    };
    if (!has_one_trade(expected) || !has_one_trade(actual)) {
        std::printf("%s %s %s: NOT COMPARED: need successful runs with one trade; "
                    "configure/run/submit failures/total/length/count: "
                    "base=%d/%d/%d/%d/%d/%zu (%s), ext=%d/%d/%d/%d/%d/%zu (%s)\n",
                    row, entry, case_name,
                    expected.configure_rc, expected.run_rc, expected.submit_failures,
                    expected.total_trades, expected.trades_len, expected.trades.size(),
                    expected.last_error.c_str(),
                    actual.configure_rc, actual.run_rc, actual.submit_failures,
                    actual.total_trades, actual.trades_len, actual.trades.size(),
                    actual.last_error.c_str());
        return false;
    }
    if (!runs_equal(expected, actual)) {
        std::printf("%s %s %s: FAIL trade differed from base; entry bar expected=%d actual=%d\n",
                    row, entry, case_name,
                    static_cast<int>(expected.trades[0].entry_bar_index),
                    static_cast<int>(actual.trades[0].entry_bar_index));
        return false;
    }
    std::printf("%s %s %s: OK\n", row, entry, case_name);
    return true;
}

bool row_r5(ConfigurePath path, const char* entry, const RunResult& baseline) {
    struct BadSizeCase {
        const char* name;
        uint32_t size;
    };
    constexpr BadSizeCase kBadCases[] = {
        {"legacy-1", kLegacySize - 1u},
        {"legacy+4", kLegacySize + 4u},
        {"full+8", kCurrentSize + 8u},
    };
    for (const BadSizeCase& c : kBadCases) {
        CallbackState state;
        const pf_native_callbacks_v1 callbacks = make_callbacks(&state);
        state.handle = strategy_native_host_create_v1(&callbacks);
        HandleGuard guard{state.handle};
        if (!state.handle) {
            std::printf("r5 %s %s: NOT COMPARED: expected a valid handle, got null\n", entry, c.name);
            return false;
        }

        const pf_native_run_spec_v1 bad_spec = make_spec(c.size, 2);
        const auto refuses = [&](const char* phase) {
            const int rc = configure_spec(state.handle, bad_spec, path);
            if (rc == PF_NATIVE_E_STRUCT) return true;
            std::printf("r5 %s %s %s: FAIL malformed configure expected=%d actual=%d\n",
                        entry, c.name, phase, PF_NATIVE_E_STRUCT, rc);
            return false;
        };
        if (!refuses("before configure")) return false;

        const pf_native_run_spec_v1 good_spec = make_spec(kCurrentSize, 0);
        RunResult after_refusal;
        after_refusal.configure_rc = configure_spec(state.handle, good_spec, path);
        if (after_refusal.configure_rc != PF_NATIVE_OK) {
            std::printf("r5 %s %s: NOT COMPARED: initial configure expected=%d actual=%d (%s)\n",
                        entry, c.name, PF_NATIVE_OK, after_refusal.configure_rc,
                        safe_last_error(state.handle).c_str());
            return false;
        }

        if (!refuses("after configure")) return false;
        execute_configured(state, after_refusal);
        if (!check_ext_run("r5", entry, c.name, baseline, after_refusal)) return false;
    }
    return true;
}

bool rows_ext() {
    const RunResult zero = run_spec(kCurrentSize, 0);
    const RunResult two = run_spec(kCurrentSize, 2);
    struct EntryPoint {
        ConfigurePath path;
        const char* name;
    };
    constexpr EntryPoint kEntries[] = {
        {ConfigurePath::Ext, "ext"},
        {ConfigurePath::ExtResult, "ext_result"},
    };
    bool ok = true;
    for (const EntryPoint& entry : kEntries) {
        const RunResult legacy = run_spec(kLegacySize, 2, entry.path);
        const bool legacy_ok = check_ext_run("r3", entry.name, "legacy", zero, legacy);
        const RunResult current = run_spec(kCurrentSize, 2, entry.path);
        const bool current_ok = check_ext_run("r4", entry.name, "full", two, current);
        const bool refusal_ok = row_r5(entry.path, entry.name, zero);
        ok = ok && legacy_ok && current_ok && refusal_ok;
    }
    return ok;
}

}  // namespace

int main() {
    const bool r1_ok = row_r1();
    const bool r2_ok = row_r2();
    const bool ext_ok = rows_ext();
    return (r1_ok && r2_ok && ext_ok) ? 0 : 1;
}
