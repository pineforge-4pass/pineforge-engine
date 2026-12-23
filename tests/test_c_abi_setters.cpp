/*
 * test_c_abi_setters.cpp — exercises the runtime-library C-ABI setter
 * entry points in src/c_abi.cpp (lines ~119-205) that the existing
 * tests/test_c_abi.c does NOT touch:
 *
 *   strategy_closed_trade_entry_incarnation, strategy_set_trace_enabled,
 *   strategy_get_last_error,
 *   strategy_set_trade_start_time, strategy_set_chart_timezone,
 *   strategy_set_syminfo_timezone / _session / _mintick / _pointvalue /
 *   _metadata / _account_currency_fx_series / _account_currency_fx_scalar,
 *   and pf_version_string.
 *
 * Each entry point begins with a null-guard (`if (!s) return;` — or
 * `if (!s || !arg) return;`) and then forwards to a BacktestEngine
 * method. We hit BOTH branches of every one:
 *
 *   1. NULL handle  → the guard returns early, must not crash / mutate.
 *   2. Valid handle → the forwarding line runs against a real engine.
 *
 * WHY C++ (not the assigned .c): the only legitimate `pf_strategy_t`
 * value is a `pineforge::BacktestEngine*`. The public `strategy_create`
 * is emitted *per compiled strategy* by the codegen — it is NOT defined
 * in libpineforge — so a unit test cannot obtain a handle through the
 * public C ABI. `BacktestEngine::on_bar` is pure-virtual, so a valid
 * handle can only come from a concrete subclass, which requires C++. We
 * still drive every assertion through the `extern "C"` C-ABI symbols
 * (declared by the public C header), which is exactly the surface under
 * test; the concrete subclass merely lets us read engine state back
 * through its protected members to prove each forwarding line ran. This
 * mirrors the engine-subclass pattern used throughout the suite (e.g.
 * test_engine_trade_accessors.cpp).
 *
 * NDEBUG-proof: uses a self-rolled CHECK that increments a failure
 * counter and returns nonzero from main(), so it fails for real even in
 * the canonical Release (-DNDEBUG) build where bare assert() is a no-op.
 */

// Include order is load-bearing: pineforge.h BEFORE engine.hpp keeps the
// per-strategy declarations visible (engine.hpp defines PINEFORGE_NO_STRATEGY_DECLS).
#include <pineforge/pineforge.h>   // the C ABI under test (extern "C")
#include <pineforge/engine.hpp>    // BacktestEngine (to mint a valid handle)
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>        // is_na (absent-metadata sentinel)

#include <cstdio>
#include <cstring>
#include <cstdint>
#include <limits>
#include <string>

static int g_fail = 0;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__,       \
                         #cond);                                               \
            ++g_fail;                                                          \
        }                                                                      \
    } while (0)

// Minimal concrete engine: a valid handle whose internal state the C-ABI
// setters mutate. The protected members are visible to this subclass, so
// we read them back to confirm each forwarding line actually ran.
namespace {
class ProbeEngine : public pineforge::source::PineStrategyHost {
public:
    void on_source_bar(const pineforge::Bar&) override {}  // never invoked here

    // Thin protected-member accessors (this subclass owns the access).
    const std::string& tz_chart()    const { return chart_timezone_; }
    bool               trace_on()    const { return trace_enabled_; }
    int64_t            trade_start() const { return trade_start_time_; }
    const std::string& sym_tz()      const { return syminfo_.timezone; }
    const std::string& sym_session() const { return syminfo_.session; }
    double             sym_mintick() const { return syminfo_.mintick; }
    double             sym_pv()      const { return syminfo_.pointvalue; }
    std::size_t        fx_points()   const {
        return account_currency_fx_timestamps_.size();
    }
    int64_t fx_timestamp(std::size_t i) const {
        return account_currency_fx_timestamps_.at(i);
    }
    double fx_rate(std::size_t i) const {
        return account_currency_fx_rates_.at(i);
    }
    double fx_scalar() const { return account_currency_fx_; }
    // get_syminfo_metadata() is protected on BacktestEngine; expose it via
    // the subclass. It returns na<double>() (NaN) for keys never injected.
    double meta(const std::string& key) const { return get_syminfo_metadata(key); }
    void append_trade(uint64_t entry_incarnation) {
        pineforge::Trade trade{};
        trade.entry_incarnation = entry_incarnation;
        trades_.push_back(trade);
    }
    // A range-end row (the position still open after the final bar) lives
    // in range_end_trades_, which the report appends BEHIND trades_.
    void append_range_end_trade(uint64_t entry_incarnation) {
        pineforge::Trade trade{};
        trade.entry_incarnation = entry_incarnation;
        trade.open_at_end = true;
        range_end_trades_.push_back(trade);
    }
};

void check_rejected_number(void (*setter)(pf_strategy_t, double), double value,
                           double previous, const char* key, const char* args) {
    ProbeEngine refused;
    pf_strategy_t handle = static_cast<pf_strategy_t>(&refused);
    setter(handle, previous);
    setter(handle, value);
    CHECK(strategy_last_run_status(handle) == 1);
    CHECK(std::strcmp(strategy_get_last_error_code(handle), "symbol_metadata_rejected") == 0);
    CHECK(std::strcmp(strategy_get_last_error_args(handle), args) == 0);
    CHECK(std::strstr(strategy_get_last_error(handle), key) != nullptr);
    CHECK(std::strstr(strategy_get_last_error(handle), std::to_string(value).c_str()) != nullptr);
    if (setter == strategy_set_syminfo_mintick)
        CHECK(refused.sym_mintick() == previous);
    else
        CHECK(refused.sym_pv() == previous);
}
}

int main() {
    // ── pf_version_string: no handle involved ───────────────────────
    const char* vs = pf_version_string();
    CHECK(vs != nullptr);
    CHECK(vs[0] != '\0');                            // non-empty
    CHECK(std::strcmp(vs, PINEFORGE_VERSION_FULL) == 0);

    // ── NULL-handle guard branch for every setter ───────────────────
    // Each must take the `if (!s ...) return;` early-out and NOT crash.
    // strategy_get_last_error(NULL) returns NULL by contract.
    strategy_set_trace_enabled(nullptr, 1);
    strategy_set_trade_start_time(nullptr, 123456789LL);
    strategy_set_chart_timezone(nullptr, "Asia/Taipei");
    strategy_set_syminfo_timezone(nullptr, "America/New_York");
    strategy_set_syminfo_session(nullptr, "0930-1600:23456");
    strategy_set_syminfo_mintick(nullptr, 0.25);
    strategy_set_syminfo_pointvalue(nullptr, 50.0);
    strategy_set_syminfo_metadata(nullptr, "shares_outstanding_total", 1.0);
    CHECK(strategy_set_account_currency_fx_series(
              nullptr, nullptr, nullptr, 0) == -1);
    CHECK(strategy_set_account_currency_fx_scalar(nullptr, 1.25) == -1);
    CHECK(strategy_set_currency_rate_series(
              nullptr, "EUR", "JPY", nullptr, nullptr, 0) == -1);
    CHECK(strategy_stream_begin(nullptr, nullptr, 0, "1", "1") == -1);
    CHECK(strategy_stream_push_tick(nullptr, nullptr) == -1);
    CHECK(strategy_stream_push_ticks(nullptr, nullptr, 0) == -1);
    CHECK(strategy_stream_advance_time(nullptr, 0) == -1);
    CHECK(strategy_stream_end(nullptr, 0) == -1);
    CHECK(strategy_stream_fill_report(nullptr, nullptr) == -1);
    CHECK(strategy_get_last_error(nullptr) == nullptr);
    CHECK(strategy_closed_trade_entry_incarnation(nullptr, 0) == 0);

    // Secondary `|| !arg` guard arms (valid handle, NULL arg) — these
    // must early-out too, leaving engine state untouched.
    ProbeEngine guard_eng;
    pf_strategy_t gh = static_cast<pf_strategy_t>(&guard_eng);
    const std::string guard_tz_before      = guard_eng.sym_tz();       // "UTC"
    const std::string guard_session_before = guard_eng.sym_session();  // "24x7"
    strategy_set_syminfo_timezone(gh, nullptr);      // !tz      → return
    strategy_set_syminfo_session(gh, nullptr);       // !session → return
    strategy_set_syminfo_metadata(gh, nullptr, 9.0); // !key     → return
    CHECK(guard_eng.sym_tz() == guard_tz_before);
    CHECK(guard_eng.sym_session() == guard_session_before);

    // ── Valid-handle forwarding branch ──────────────────────────────
    ProbeEngine eng;
    pf_strategy_t h = static_cast<pf_strategy_t>(&eng);

    // last_error() defaults to empty string on a fresh engine; the C ABI
    // returns the c_str() of that → non-NULL and empty.
    const char* err = strategy_get_last_error(h);
    CHECK(err != nullptr);
    CHECK(err[0] == '\0');

    // Closed-trade physical identity is runtime-owned, bounds-checked, and
    // preserves zero for legacy/synthetic rows without order provenance.
    CHECK(strategy_closed_trade_entry_incarnation(h, -1) == 0);
    CHECK(strategy_closed_trade_entry_incarnation(h, 0) == 0);
    eng.append_trade(0);
    eng.append_trade(UINT64_C(0x123456789abcdef0));
    CHECK(strategy_closed_trade_entry_incarnation(h, 0) == 0);
    CHECK(strategy_closed_trade_entry_incarnation(h, 1)
          == UINT64_C(0x123456789abcdef0));
    CHECK(strategy_closed_trade_entry_incarnation(h, 2) == 0);

    // round-4b F3: the index is a REPORT row index — trades_ followed by
    // range_end_trades_ (fill_trades_section) — so the range-end row at
    // index trade_count() reads its own incarnation. Pre-fix the accessor
    // bounded by trade_count() and returned 0 for every range-end row.
    eng.append_range_end_trade(UINT64_C(0x0fedcba987654321));
    CHECK(eng.trade_count() == 2);                       // Pine-visible count unchanged
    CHECK(eng.report_trade_count() == 3);
    CHECK(strategy_closed_trade_entry_incarnation(h, 2)
          == UINT64_C(0x0fedcba987654321));             // pre-fix: 0
    CHECK(strategy_closed_trade_entry_incarnation(h, 3) == 0);
    CHECK(strategy_closed_trade_entry_incarnation(h, 0) == 0);
    CHECK(strategy_closed_trade_entry_incarnation(h, 1)
          == UINT64_C(0x123456789abcdef0));

    // trace_enabled: default false → 1/non-zero maps to true, 0 to false.
    CHECK(eng.trace_on() == false);
    strategy_set_trace_enabled(h, 1);
    CHECK(eng.trace_on() == true);
    strategy_set_trace_enabled(h, 0);
    CHECK(eng.trace_on() == false);
    strategy_set_trace_enabled(h, 7);                // any non-zero → true
    CHECK(eng.trace_on() == true);

    // trade_start_time: default is INT64_MIN; the setter forwards verbatim.
    CHECK(eng.trade_start() == std::numeric_limits<int64_t>::min());
    strategy_set_trade_start_time(h, 1700000000000LL);
    CHECK(eng.trade_start() == 1700000000000LL);

    // chart_timezone: default empty; a non-empty value is stored as-is,
    // and NULL normalises back to the empty-string (legacy UTC fast path).
    CHECK(eng.tz_chart().empty());
    strategy_set_chart_timezone(h, "Asia/Taipei");
    CHECK(eng.tz_chart() == std::string("Asia/Taipei"));
    strategy_set_chart_timezone(h, nullptr);
    CHECK(eng.tz_chart().empty());

    // syminfo timezone / session forward the C string into syminfo_.
    CHECK(eng.sym_tz() == std::string("UTC"));        // constructor default
    strategy_set_syminfo_timezone(h, "America/New_York");
    CHECK(eng.sym_tz() == std::string("America/New_York"));
    CHECK(eng.sym_session() == std::string("24x7"));  // constructor default
    strategy_set_syminfo_session(h, "0930-1600:23456");
    CHECK(eng.sym_session() == std::string("0930-1600:23456"));

    // Refused numbers keep the prior value and record their typed refusal.
    // Each refusal has its own handle so an earlier first cause cannot mask it.
    CHECK(eng.sym_mintick() == 0.01);                 // constructor default
    strategy_set_syminfo_mintick(h, 0.25);
    CHECK(eng.sym_mintick() == 0.25);
    check_rejected_number(strategy_set_syminfo_mintick, 0.0, 0.25,
                          "price tick", "{\"field\":\"price_tick\"}");
    check_rejected_number(strategy_set_syminfo_mintick, -1.0, 0.25,
                          "price tick", "{\"field\":\"price_tick\"}");

    // A price table that cannot be read gets the refusal the header names, and the
    // table already held stays.
    {
        ProbeEngine banded;
        pf_strategy_t handle = static_cast<pf_strategy_t>(&banded);
        const double thresholds[] = {100.0}, ticks[] = {0.5, 1.0}, unreadable[] = {0.5, 0.0};
        CHECK(strategy_set_syminfo_tick_table(handle, thresholds, ticks, 1) == 0);
        CHECK(strategy_set_syminfo_tick_table(handle, thresholds, unreadable, 1) == -1);
        CHECK(std::strcmp(strategy_get_last_error_code(handle), "symbol_metadata_rejected") == 0);
        CHECK(std::strcmp(strategy_get_last_error_args(handle),
                          "{\"field\":\"price_tick_table\"}") == 0);
        CHECK(banded.price_tick_table().tick_at(100.0) == 1.0);
    }

    // pointvalue: positive accepted; zero records the symbol metadata refusal.
    CHECK(eng.sym_pv() == 1.0);                        // constructor default
    strategy_set_syminfo_pointvalue(h, 50.0);
    CHECK(eng.sym_pv() == 50.0);
    check_rejected_number(strategy_set_syminfo_pointvalue, 0.0, 50.0,
                          "point value", "{\"field\":\"point_value\"}");

    // metadata: forwards (key, value) into the engine's metadata map,
    // surfaced via the public get_syminfo_metadata(). Absent → na (NaN).
    CHECK(pineforge::is_na(eng.meta("shares_outstanding_total")));
    strategy_set_syminfo_metadata(h, "shares_outstanding_total", 12345.0);
    CHECK(eng.meta("shares_outstanding_total") == 12345.0);
    // A key that was never injected still reports na.
    CHECK(pineforge::is_na(eng.meta("never_injected")));

    // Timestamped account-currency FX: the C ABI validates the complete input
    // before replacing engine configuration, copies caller-owned arrays, and
    // treats n=0 as an explicit clear. Every malformed shape fails atomically.
    int64_t fx_ts[] = {1000, 2000};
    double fx_rates[] = {1.001, 1.002};
    CHECK(strategy_set_account_currency_fx_series(
              h, fx_ts, fx_rates, 2) == 0);
    CHECK(eng.fx_points() == 2);
    CHECK(eng.fx_timestamp(0) == 1000);
    CHECK(eng.fx_timestamp(1) == 2000);
    CHECK(eng.fx_rate(0) == 1.001);
    CHECK(eng.fx_rate(1) == 1.002);

    // Caller mutation after the setter returns cannot alter the installed
    // provider; the ABI owns a deep copy rather than retaining raw pointers.
    fx_ts[0] = -1;
    fx_rates[0] = 99.0;
    CHECK(eng.fx_timestamp(0) == 1000);
    CHECK(eng.fx_rate(0) == 1.001);

    const int64_t one_ts[] = {3000};
    const double one_rate[] = {1.003};
    CHECK(strategy_set_account_currency_fx_series(
              h, one_ts, one_rate, -1) == -1);
    CHECK(strategy_set_account_currency_fx_series(
              h, nullptr, one_rate, 1) == -1);
    CHECK(strategy_set_account_currency_fx_series(
              h, one_ts, nullptr, 1) == -1);

    const int64_t duplicate_ts[] = {3000, 3000};
    const int64_t unsorted_ts[] = {4000, 3000};
    const int64_t sorted_ts[] = {3000, 4000};
    const double two_rates[] = {1.003, 1.004};
    const double nan_rates[] = {
        1.003, std::numeric_limits<double>::quiet_NaN()};
    const double inf_rates[] = {
        1.003, std::numeric_limits<double>::infinity()};
    const double zero_rates[] = {1.003, 0.0};
    const double negative_rates[] = {1.003, -1.0};
    CHECK(strategy_set_account_currency_fx_series(
              h, duplicate_ts, two_rates, 2) == -1);
    CHECK(strategy_set_account_currency_fx_series(
              h, unsorted_ts, two_rates, 2) == -1);
    CHECK(strategy_set_account_currency_fx_series(
              h, sorted_ts, nan_rates, 2) == -1);
    CHECK(strategy_set_account_currency_fx_series(
              h, sorted_ts, inf_rates, 2) == -1);
    CHECK(strategy_set_account_currency_fx_series(
              h, sorted_ts, zero_rates, 2) == -1);
    CHECK(strategy_set_account_currency_fx_series(
              h, sorted_ts, negative_rates, 2) == -1);

    // Every rejected replacement above leaves the original copied provider
    // intact. Clearing is the sole successful empty-provider transition.
    CHECK(eng.fx_points() == 2);
    CHECK(eng.fx_timestamp(0) == 1000);
    CHECK(eng.fx_timestamp(1) == 2000);
    CHECK(eng.fx_rate(0) == 1.001);
    CHECK(eng.fx_rate(1) == 1.002);
    CHECK(strategy_set_account_currency_fx_series(
              h, nullptr, nullptr, 0) == 0);
    CHECK(eng.fx_points() == 0);

    // Scalar account-currency FX: the export forwards a finite positive rate
    // and answers 0; an invalid rate answers -1 and the engine is back on its
    // 1.0 fallback.
    CHECK(eng.fx_scalar() == 1.0);                    // constructor default
    CHECK(strategy_set_account_currency_fx_scalar(h, 1.25) == 0);
    CHECK(eng.fx_scalar() == 1.25);
    CHECK(strategy_set_account_currency_fx_scalar(h, 0.0) == -1);
    CHECK(eng.fx_scalar() == 1.0);

    // ── Historical -> realtime lifecycle wrappers ─────────────────
    ProbeEngine stream_eng;
    pf_strategy_t sh = static_cast<pf_strategy_t>(&stream_eng);
    pf_bar_t warmup{};
    warmup.open = warmup.high = warmup.low = warmup.close = 100.0;
    warmup.volume = 2.0;
    warmup.timestamp = 0;
    CHECK(strategy_stream_begin(sh, &warmup, 1, "1", "1") == 0);

    // Timestamped FX is not supported by the realtime scheduler. Installing a
    // curve after stream_begin must fail atomically; otherwise callers could
    // bypass the begin-time fail-closed check.
    const int64_t stream_fx_ts[] = {0};
    const double stream_fx_rates[] = {1.001};
    CHECK(strategy_set_account_currency_fx_series(
              sh, stream_fx_ts, stream_fx_rates, 1) == -1);

    pf_trade_tick_t tick{};
    tick.timestamp = 60010;
    tick.sequence = 7;
    tick.price = 101.0;
    tick.quantity = 0.5;
    CHECK(strategy_stream_push_tick(sh, &tick) == 0);
    CHECK(strategy_stream_push_ticks(sh, nullptr, 0) == 0);
    CHECK(strategy_stream_advance_time(sh, 120000) == 0);

    pf_report_t report{};
    CHECK(strategy_stream_fill_report(sh, &report) == 0);
    CHECK(report.input_bars_processed == 2);
    CHECK(report.script_bars_processed == 2);
    pineforge::BacktestEngine::free_report(
        reinterpret_cast<pineforge::ReportC*>(&report));
    CHECK(strategy_stream_end(sh, 0) == 0);

    if (g_fail == 0) {
        std::printf("test_c_abi_setters: OK (pineforge %s)\n", vs);
        return 0;
    }
    std::fprintf(stderr, "test_c_abi_setters: %d FAILURES\n", g_fail);
    return 1;
}
