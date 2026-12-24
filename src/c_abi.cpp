/*
 * c_abi.cpp — runtime-side implementation of the public C ABI declared
 * in <pineforge/pineforge.h>.
 *
 * Contains:
 *   - Layout-compatibility static_asserts between the public C PODs
 *     and the internal C++ types they mirror. If any of these trip,
 *     the C ABI has drifted from the internal representation — fix
 *     BEFORE shipping a .so that consumers depend on.
 *   - The runtime-library-side `extern "C"` symbols (the closed-trade
 *     incarnation accessor, setters, strategy_get_last_error,
 *     strategy_get_last_error_code, strategy_get_last_error_args,
 *     strategy_get_run_warnings, strategy_write_run_warnings_v1, the
 *     security-feed and symbol-data setters (including the two borrowed
 *     feed exports), strategy_set_chart_bars, the strategy_stream_*
 *     lifecycle including strategy_stream_push_calculation,
 *     the strategy_outputs_* readers, native stream bar
 *     input/action polling/fingerprint/API-version exports, strategy_stream_engine_layout_version, the live-runtime
 *     surface (strategy_request_abort, strategy_last_run_status,
 *     strategy_set_realtime_tail, strategy_set_probe_suppress_tail_logic,
 *     strategy_set_path_order, strategy_last_bar_dual_entry_path,
 *     strategy_set_broker_state_hash_recording, strategy_broker_state_hash,
 *     strategy_state_query_status_v1,
 *     strategy_pending_orders_len, strategy_pending_order_get,
 *     strategy_pending_order_layout, strategy_pending_order_fill_qty,
 *     strategy_pending_order_level_resolved,
 *     strategy_pending_order_effective_levels, strategy_trail_best_price,
 *     strategy_position_avg_price, strategy_position_cycle_seq,
 *     strategy_closed_trade_entry_id, strategy_closed_trade_entry_comment,
 *     strategy_closed_trade_exit_id, strategy_closed_trade_exit_comment,
 *     strategy_closed_trade_close_cause,
 *     strategy_release_run_results_v1 (completed run scratch release),
 *     strategy_position_size, strategy_current_equity,
 *     strategy_initial_capital, strategy_net_profit_sum,
 *     strategy_report_pointvalue, strategy_set_report_replay_v1,
 *     strategy_set_trade_totals_fd_v1,
 *     strategy_script_bars_processed), pf_output_series_limit_set_checked/pf_output_series_limit_failure,
 *     pf_map_pairs_limit_set_checked, pf_array_elements_limit_set_checked, pf_matrix_elements_limit_set_checked,
 *     pf_ta_lookback_limit_set_checked, strategy_set_account_currency_fx_scalar, strategy_set_currency_rate_series,
 *     pf_version_get/pf_version_string, pf_abi_version, strategy_execution_contract,
 *     strategy_configure_native_v1, strategy_configure_native_fx_curve_v1,
 *     strategy_configure_native_fx_curve_ext_v1,
 *     pf_execution_observer_version, strategy_set_execution_observer_v1,
 *     strategy_execution_observation_v1, pf_selected_window_version, pf_report_sink_version,
 *     strategy_set_selected_window_v1, strategy_selected_window_counts_v1,
 *     strategy_set_report_sink_v1, strategy_set_report_sink_fd_v1, strategy_report_sink_receipt_v1,
 *     strategy_set_scratch_tables_v1, strategy_set_scratch_live_order_ids_limit_v1,
 *     strategy_report_sink_summary_v1, strategy_set_cache_policy_v1, strategy_set_scratch_io_policy_v1,
 *     pf_report_scratch_arena_stats, pf_report_cache_stats,
 *     strategy_require_report_scratch_arena_v1,
 *     strategy_report_sink_diagnostics_v1, strategy_memory_plan_v1, pf_bar_csv_read_v1, pf_report_rows_take_v1,
 *     pf_run_abort_install_sigterm_v1, pf_run_abort_requested_v1,
 *     pf_run_abort_restore_sigterm_v1 — the
 *     authoritative list is EXPECTED_RUNTIME in scripts/check_c_abi_runtime.py (CI). Other
 *     `extern "C"` symbols listed in pineforge.h (strategy_create,
 *     run_backtest, etc.) are emitted per-compiled-strategy by the
 *     codegen, not here.
 */

// Include order is load-bearing: pineforge.h BEFORE engine.hpp keeps the
// per-strategy declarations visible so definitions here are prototype-checked.
// engine.hpp defines PINEFORGE_NO_STRATEGY_DECLS, which suppresses them. The
// two v1 headers follow pineforge.h for the same reason.
#include <pineforge/pineforge.h>
#include <pineforge/execution_observer.h>
#include <pineforge/selected_window.h>
#include <pineforge/engine.hpp>
#include <pineforge/native_host.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/query_refusal.hpp>
#include <pineforge/detail/list_limits.hpp>
#include <pineforge/detail/scratch_arena.hpp>
#include <pineforge/bar.hpp>
#include <pineforge/magnifier.hpp>
#include <cstddef>
#include <cstdint>
#include <cerrno>
#include <limits>
#include <cstring>
#include <exception>
#include <string>
#include <utility>
#include <vector>
#include <signal.h>
#include "run_abort.hpp"
#include "retired_trade_history_read.hpp"
#include "native_execution_consumer.hpp"
#include "run_results_errors.hpp"
namespace pineforge {
void clear_native_c_host_refusal_error(BacktestEngine* engine) noexcept;
bool copy_native_symbol_metadata(const pf_native_run_spec_v1& in, NativeRunSpec& out);
bool native_c_host_in_postrun_hook_frame(BacktestEngine* engine) noexcept;
inline namespace engine_script_run_v23 { void native_stream_snapshot_report(BacktestEngine* engine, ReportC* out); }
inline namespace engine_script_run_v23 { bool native_selected_query_closed(const BacktestEngine* engine) noexcept; }
inline namespace engine_script_run_v23 {
const char* native_run_warnings(const BacktestEngine*) noexcept;
int native_write_run_warnings(const BacktestEngine*, int (*)(void*, const char*, std::uint64_t),
                              void*) noexcept;
// The private bridges behind the execution observer and selected-window
// exports at the end of this file. The native consumer defines them and owns
// every null, size, version and state check; the exports only delegate.
int native_set_execution_observer_v1(BacktestEngine*, const pf_execution_observer_v1*) noexcept;
int native_execution_observation_v1(const BacktestEngine*, pf_execution_observation_v1*) noexcept;
int native_set_selected_window_v1(BacktestEngine*, const pf_selected_window_config_v1*) noexcept;
int native_selected_window_counts_v1(const BacktestEngine*, pf_selected_window_counts_v1*) noexcept;
void native_latch_void_setter_refusal(BacktestEngine*, const std::exception*) noexcept;
}
}

namespace {

volatile sig_atomic_t run_sigterm_stop = 0;
struct sigaction previous_sigterm {};
bool sigterm_installed = false;

void run_sigterm_handler(int) noexcept {
    run_sigterm_stop = 1;
}

/* A refusal that escaped a non-void C entry point as an exception: its what() and
 * its run-failure code (run_failure.hpp) beside the handle, so a refusal reads
 * back the reason through strategy_get_last_error / _code. A NULL handle has
 * nowhere to keep it, and a handle whose run already failed keeps that run's
 * own text and code. Never throws: it runs on the C boundary. */
void note_cabi_refusal(pf_strategy_t s, const std::exception* error) noexcept {
    if (!s) return;
    try {
        auto& engine = *static_cast<pineforge::BacktestEngine*>(s);
        if (engine.last_run_status() != 0
            && pineforge::run_failure_value_of(engine).code != pineforge::RunFailureCode::none) {
            return;
        }
        if (error) {
            pineforge::note_run_failure(engine, std::string(error->what()),
                                        pineforge::classify_run_failure(*error));
        } else {
            pineforge::note_run_failure(engine, "unknown C++ exception",
                                        pineforge::RunFailureCode::engine_unclassified_error);
        }
    } catch (...) {
    }
}

template <typename Fn>
void pf_cabi_void(pf_strategy_t s, Fn&& fn) noexcept {
    try {
        std::forward<Fn>(fn)();
    } catch (const pineforge::SelectedWindowQueryAfterSeal&) {
        // A documented refusal, observed through strategy_state_query_status_v1.
        // It leaves the run's error, status and first cause untouched.
    } catch (const std::exception& error) {
        if (s) pineforge::native_latch_void_setter_refusal(
            static_cast<pineforge::BacktestEngine*>(s), &error);
    } catch (...) {
        if (s) pineforge::native_latch_void_setter_refusal(
            static_cast<pineforge::BacktestEngine*>(s), nullptr);
    }
}

template <typename Fn>
int pf_cabi_int(pf_strategy_t s, Fn&& fn) noexcept {
    try {
        return std::forward<Fn>(fn)();
    } catch (const std::exception& error) {
        note_cabi_refusal(s, &error);
        return -1;
    } catch (...) {
        note_cabi_refusal(s, nullptr);
        return -1;
    }
}

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic error "-Wswitch"
#endif
pf_native_fx_curve_error_t fx_curve_error_word(
        pineforge::NativeFxCurveError error) noexcept {
    switch (error) {
    case pineforge::NativeFxCurveError::None:
        return PF_NATIVE_FX_CURVE_ERROR_NONE;
    case pineforge::NativeFxCurveError::LengthMismatch:
        return PF_NATIVE_FX_CURVE_ERROR_LENGTH_MISMATCH;
    case pineforge::NativeFxCurveError::NotStrictlyIncreasing:
        return PF_NATIVE_FX_CURVE_ERROR_NOT_STRICTLY_INCREASING;
    case pineforge::NativeFxCurveError::NotFinitePositive:
        return PF_NATIVE_FX_CURVE_ERROR_NOT_FINITE_POSITIVE;
    case pineforge::NativeFxCurveError::AllocationFailure:
        return PF_NATIVE_FX_CURVE_ERROR_ALLOCATION_FAILURE;
    case pineforge::NativeFxCurveError::WrongPhase:
        return PF_NATIVE_FX_CURVE_ERROR_WRONG_PHASE;
    }
    std::terminate();
}
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

int configure_native_fx_curve_cabi(
        pf_strategy_t s, const pf_native_fx_curve_v1* curve,
        pf_native_fx_curve_error_t* error, std::uint64_t* index) noexcept {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        auto* engine = static_cast<pineforge::BacktestEngine*>(s);
        if (!engine->native_bound()) return -1;
        auto* host = dynamic_cast<pineforge::NativeStrategyHost*>(engine);
        if (!host) return -1;
        pineforge::clear_native_c_host_refusal_error(engine);
        if (!curve) return -1;
        if (curve->struct_size != sizeof(pf_native_fx_curve_v1)) return -1;
        if (curve->n > 0 && (!curve->effective_from_ms || !curve->account_per_quote)) return -1;

        const auto result = host->configure_native_fx_pairs(
            curve->effective_from_ms, curve->account_per_quote, curve->n);
        if (error) *error = fx_curve_error_word(result.validation.error);
        if (index) *index = static_cast<std::uint64_t>(result.validation.index);
        return result.status == pineforge::NativeSetupStatus::Applied ? 0 : -1;
    });
}

}  // namespace

namespace pineforge {
const pf_field_desc_t* pending_order_layout(int* count);
}  // namespace pineforge

static_assert(offsetof(pf_cache_policy_v1, struct_size) == 0,
              "cache policy size must be the first field");
static_assert(offsetof(pf_cache_policy_entry_v1, kind) == 0,
              "cache policy entry kind must be the first field");
static_assert(sizeof(void*) != 8 ||
              (sizeof(pf_cache_policy_entry_v1) == 16
               && alignof(pf_cache_policy_entry_v1) == 8
               && offsetof(pf_cache_policy_entry_v1, reserved) == 4
               && offsetof(pf_cache_policy_entry_v1, capacity_bytes) == 8
               && sizeof(pf_cache_policy_v1) == 32
               && alignof(pf_cache_policy_v1) == 8
               && offsetof(pf_cache_policy_v1, version) == 4
               && offsetof(pf_cache_policy_v1, entry_count) == 8
               && offsetof(pf_cache_policy_v1, entries) == 16
               && offsetof(pf_cache_policy_v1, reserved) == 24),
              "cache policy LP64 layout must match the host descriptor");

/* ── Bar layout parity ──────────────────────────────────────────── */

static_assert(sizeof(pf_bar_t) == sizeof(pineforge::Bar),
              "pf_bar_t / pineforge::Bar size mismatch");
static_assert(offsetof(pf_bar_t, open) == offsetof(pineforge::Bar, open),
              "pf_bar_t::open offset mismatch");
static_assert(offsetof(pf_bar_t, high) == offsetof(pineforge::Bar, high),
              "pf_bar_t::high offset mismatch");
static_assert(offsetof(pf_bar_t, low) == offsetof(pineforge::Bar, low),
              "pf_bar_t::low offset mismatch");
static_assert(offsetof(pf_bar_t, close) == offsetof(pineforge::Bar, close),
              "pf_bar_t::close offset mismatch");
static_assert(offsetof(pf_bar_t, volume) == offsetof(pineforge::Bar, volume),
              "pf_bar_t::volume offset mismatch");
static_assert(offsetof(pf_bar_t, timestamp) == offsetof(pineforge::Bar, timestamp),
              "pf_bar_t::timestamp offset mismatch");

/* ── Normalized trade-tick layout parity ───────────────────────── */

static_assert(sizeof(pf_trade_tick_t) == sizeof(pineforge::TradeTick),
              "pf_trade_tick_t / pineforge::TradeTick size mismatch");
static_assert(offsetof(pf_trade_tick_t, timestamp)
                  == offsetof(pineforge::TradeTick, timestamp),
              "pf_trade_tick_t::timestamp offset mismatch");
static_assert(offsetof(pf_trade_tick_t, sequence)
                  == offsetof(pineforge::TradeTick, sequence),
              "pf_trade_tick_t::sequence offset mismatch");
static_assert(offsetof(pf_trade_tick_t, price)
                  == offsetof(pineforge::TradeTick, price),
              "pf_trade_tick_t::price offset mismatch");
static_assert(offsetof(pf_trade_tick_t, quantity)
                  == offsetof(pineforge::TradeTick, quantity),
              "pf_trade_tick_t::quantity offset mismatch");

/* ── Trade layout parity ────────────────────────────────────────── */

static_assert(sizeof(pf_trade_t) == sizeof(pineforge::TradeC),
              "pf_trade_t / pineforge::TradeC size mismatch");
static_assert(offsetof(pf_trade_t, entry_time) == offsetof(pineforge::TradeC, entry_time),
              "pf_trade_t::entry_time offset mismatch");
static_assert(offsetof(pf_trade_t, exit_time) == offsetof(pineforge::TradeC, exit_time),
              "pf_trade_t::exit_time offset mismatch");
static_assert(offsetof(pf_trade_t, entry_price) == offsetof(pineforge::TradeC, entry_price),
              "pf_trade_t::entry_price offset mismatch");
static_assert(offsetof(pf_trade_t, qty) == offsetof(pineforge::TradeC, qty),
              "pf_trade_t::qty offset mismatch");
static_assert(offsetof(pf_trade_t, commission) == offsetof(pineforge::TradeC, commission),
              "pf_trade_t::commission offset mismatch");
static_assert(offsetof(pf_trade_t, entry_bar_index) == offsetof(pineforge::TradeC, entry_bar_index),
              "pf_trade_t::entry_bar_index offset mismatch");
static_assert(offsetof(pf_trade_t, exit_bar_index) == offsetof(pineforge::TradeC, exit_bar_index),
              "pf_trade_t::exit_bar_index offset mismatch");
static_assert(offsetof(pf_trade_t, open_at_end) == offsetof(pineforge::TradeC, open_at_end),
              "pf_trade_t::open_at_end offset mismatch");
static_assert(offsetof(pf_trade_t, entry_commission) == offsetof(pineforge::TradeC, entry_commission),
              "pf_trade_t::entry_commission offset mismatch");

/* ── SecurityDiag layout parity ─────────────────────────────────── */
/* The middle two fields differ in name (complete_count / partial_count
 * vs the internal C++ names) but layout is identical. Size + first +
 * last field offsets cover the whole struct. */

static_assert(sizeof(pf_security_diag_t) == sizeof(pineforge::SecurityDiagC),
              "pf_security_diag_t / pineforge::SecurityDiagC size mismatch");
static_assert(offsetof(pf_security_diag_t, sec_id) == offsetof(pineforge::SecurityDiagC, sec_id),
              "pf_security_diag_t::sec_id offset mismatch");
static_assert(offsetof(pf_security_diag_t, feed_count) == offsetof(pineforge::SecurityDiagC, feed_count),
              "pf_security_diag_t::feed_count offset mismatch");

/* ── TraceEntry layout parity ───────────────────────────────────── */

static_assert(sizeof(pf_trace_entry_t) == sizeof(pineforge::TraceEntryC),
              "pf_trace_entry_t / pineforge::TraceEntryC size mismatch");
static_assert(offsetof(pf_trace_entry_t, timestamp) == offsetof(pineforge::TraceEntryC, timestamp),
              "pf_trace_entry_t::timestamp offset mismatch");
static_assert(offsetof(pf_trace_entry_t, value) == offsetof(pineforge::TraceEntryC, value),
              "pf_trace_entry_t::value offset mismatch");

/* ── Report layout parity ───────────────────────────────────────── */

static_assert(sizeof(pf_report_t) == sizeof(pineforge::ReportC),
              "pf_report_t / pineforge::ReportC size mismatch");
static_assert(offsetof(pf_report_t, total_trades) == offsetof(pineforge::ReportC, total_trades),
              "pf_report_t::total_trades offset mismatch");
static_assert(offsetof(pf_report_t, trades) == offsetof(pineforge::ReportC, trades),
              "pf_report_t::trades offset mismatch");
static_assert(offsetof(pf_report_t, net_profit) == offsetof(pineforge::ReportC, net_profit),
              "pf_report_t::net_profit offset mismatch");
static_assert(offsetof(pf_report_t, security_diag) == offsetof(pineforge::ReportC, security_diag),
              "pf_report_t::security_diag offset mismatch");
static_assert(offsetof(pf_report_t, trace_names_len) == offsetof(pineforge::ReportC, trace_names_len),
              "pf_report_t::trace_names_len tail offset mismatch");
static_assert(offsetof(pf_report_t, metrics) == offsetof(pineforge::ReportC, metrics),
              "pf_report_t::metrics offset mismatch");
static_assert(offsetof(pf_report_t, equity_curve) == offsetof(pineforge::ReportC, equity_curve),
              "pf_report_t::equity_curve offset mismatch");
static_assert(offsetof(pf_report_t, equity_curve_len) == offsetof(pineforge::ReportC, equity_curve_len),
              "pf_report_t::equity_curve_len offset mismatch");
static_assert(offsetof(pf_report_t, broker_state_hash) == offsetof(pineforge::ReportC, broker_state_hash),
              "pf_report_t::broker_state_hash offset mismatch");
static_assert(offsetof(pf_report_t, broker_state_hash_len) == offsetof(pineforge::ReportC, broker_state_hash_len),
              "pf_report_t::broker_state_hash_len offset mismatch");

/* ── Equity-stats layout (R5 gap lane P2c; removal for 1.0, lane REL10) ── */
/* sharpe_monthly / sortino_monthly are plain doubles again: their pre-1.0
 * spellings sharpe_tv / sortino_tv, which shared that storage through an
 * anonymous union, were removed for 1.0. These assertions pin the numbers
 * measured on 1974e87e, the commit before the union (arm64 macOS and the
 * LP64 C ABI generally): sizeof 120, the pair at 48 and 56, and
 * pf_metrics_t::equity at 648. Neither the union nor its removal moved an
 * offset or a size. */
static_assert(sizeof(pf_equity_stats_t) == 120,
              "pf_equity_stats_t size moved");
static_assert(offsetof(pf_equity_stats_t, sharpe_monthly) == 48,
              "pf_equity_stats_t::sharpe_monthly offset moved");
static_assert(offsetof(pf_equity_stats_t, sortino_monthly) == 56,
              "pf_equity_stats_t::sortino_monthly offset moved");
static_assert(offsetof(pf_equity_stats_t, sharpe_bar) == 64,
              "pf_equity_stats_t::sharpe_bar offset moved");
static_assert(offsetof(pf_equity_stats_t, open_pl) == 112,
              "pf_equity_stats_t::open_pl tail offset moved");
static_assert(offsetof(pf_metrics_t, equity) == 648,
              "pf_metrics_t::equity offset moved");
static_assert(sizeof(pf_metrics_t) == 768, "pf_metrics_t size moved");

/* ── Magnifier distribution enum parity ─────────────────────────── */

static_assert(static_cast<int>(pineforge::MagnifierDistribution::UNIFORM)      == PF_MAGNIFIER_UNIFORM,
              "MagnifierDistribution::UNIFORM enum value mismatch");
static_assert(static_cast<int>(pineforge::MagnifierDistribution::COSINE)       == PF_MAGNIFIER_COSINE,
              "MagnifierDistribution::COSINE enum value mismatch");
static_assert(static_cast<int>(pineforge::MagnifierDistribution::TRIANGLE)     == PF_MAGNIFIER_TRIANGLE,
              "MagnifierDistribution::TRIANGLE enum value mismatch");
static_assert(static_cast<int>(pineforge::MagnifierDistribution::ENDPOINTS)    == PF_MAGNIFIER_ENDPOINTS,
              "MagnifierDistribution::ENDPOINTS enum value mismatch");
static_assert(static_cast<int>(pineforge::MagnifierDistribution::FRONT_LOADED) == PF_MAGNIFIER_FRONT_LOADED,
              "MagnifierDistribution::FRONT_LOADED enum value mismatch");
static_assert(static_cast<int>(pineforge::MagnifierDistribution::BACK_LOADED)  == PF_MAGNIFIER_BACK_LOADED,
              "MagnifierDistribution::BACK_LOADED enum value mismatch");

/* ───────────────────────────────────────────────────────────────────
 * Runtime-library-side extern "C" implementations.
 *
 * These live in libpineforge.a (statically linked into every compiled
 * strategy .so), so consumers find them via dlsym on any .so. The
 * other extern "C" symbols listed in pineforge.h are emitted PER
 * STRATEGY by the codegen (in emit_top.py::_emit_extern_c).
 * ─────────────────────────────────────────────────────────────────── */

namespace pineforge {
bool run_sigterm_requested() noexcept {
    return sigterm_installed && run_sigterm_stop != 0;
}
} // namespace pineforge

extern "C" {

PF_API int pf_run_abort_install_sigterm_v1(void) {
    // The caller blocks SIGTERM across installation. Repeated installation
    // must not clear a cancellation that already arrived.
    if (sigterm_installed) return 0;
    struct sigaction action {};
    action.sa_handler = run_sigterm_handler;
    action.sa_flags = SA_RESTART;
    if (sigemptyset(&action.sa_mask) != 0) return -1;
    run_sigterm_stop = 0;
    if (::sigaction(SIGTERM, &action, &previous_sigterm) != 0) return -1;
    sigterm_installed = true;
    return 0;
}

PF_API int pf_run_abort_requested_v1(void) {
    return pineforge::run_sigterm_requested() ? 1 : 0;
}

PF_API int pf_run_abort_restore_sigterm_v1(void) {
    if (!sigterm_installed) return 0;
    if (::sigaction(SIGTERM, &previous_sigterm, nullptr) != 0) return -1;
    sigterm_installed = false;
    return 0;
}

/* trade_index is a REPORT row index: pf_report_t::trades is trades_ followed
 * by range_end_trades_ (fill_trades_section, engine_report.cpp), so the
 * accessor uses closed_trade_close_cause's -1 as the report-index check;
 * get_report_trade keeps global indices, including after a sealed prefix.
 *
 * round-4b F3: this bounded the index by trade_count() == trades_.size(),
 * so every range-end row (the position still open after the final bar,
 * ABI v3's open_at_end) read as out of range and returned 0 — an empty
 * "Engine entry incarnation" on the run_strategy.py CSV. The grader then
 * failed closed on the identity gate and the verifier ladder rejected the
 * TV-identical trim candidate for ena-grid (XAUUSD 1D), even though the
 * engine's per-lot range-end rows themselves matched TV (xau-grid 6/6,
 * silicon 9/9 rows). The row is built from the open
 * pyramid lot, so it carries that lot's entry_incarnation like any other
 * close. No struct changed by this accessor (PF_ABI_VERSION is 5). */
PF_API uint64_t strategy_closed_trade_entry_incarnation(
        pf_strategy_t s, int trade_index) {
    if (!s) return 0;
    const auto* engine = static_cast<const pineforge::BacktestEngine*>(s);
    try {
        if (engine->closed_trade_close_cause(trade_index) < 0) return 0;
        return engine->get_report_trade(trade_index).entry_incarnation;
    } catch (const pineforge::detail::RetiredTradeHistoryRead& error) {
        note_cabi_refusal(s, &error);
        return 0;
    } catch (...) {
        return 0;
    }
}

/* ABI v4 live-runtime surface (task 9): closed-trade id / comment
 * string accessors, indexing the same REPORT row space as
 * strategy_closed_trade_entry_incarnation above (trades_ then
 * range_end_trades_). These read Trade::entry_id / entry_comment / exit_id /
 * exit_comment directly rather than through the protected BacktestEngine::
 * closed_trade_entry_id / _entry_comment / _exit_id / _exit_comment methods
 * -- those are a DIFFERENT, narrower accessor (strategy.closedtrades.* scope:
 * trades_ only, no range-end rows) already declared with these exact names,
 * so a same-name report-row overload is not possible.
 *
 * Each function borrows a separate string until its next call on this
 * handle, the next run(), stream call or release, whichever comes first.
 * NULL on a NULL handle, out-of-range, policy-erased or released row; retained
 * sealed rows are readable until release. Released rows set the last error. */
PF_API const char* strategy_closed_trade_entry_id(pf_strategy_t s, int trade_index) {
    if (!s) return nullptr;
    const auto* engine = static_cast<const pineforge::BacktestEngine*>(s);
    try {
        if (engine->closed_trade_close_cause(trade_index) < 0) return nullptr;
        return pineforge::TradeLedger::report_text(*engine, trade_index,
                                                    pineforge::TradeLedger::ReportText::EntryId);
    } catch (const pineforge::detail::RetiredTradeHistoryRead& error) {
        note_cabi_refusal(s, &error);
        return nullptr;
    } catch (...) {
        return nullptr;
    }
}

PF_API const char* strategy_closed_trade_entry_comment(pf_strategy_t s, int trade_index) {
    if (!s) return nullptr;
    const auto* engine = static_cast<const pineforge::BacktestEngine*>(s);
    try {
        if (engine->closed_trade_close_cause(trade_index) < 0) return nullptr;
        return pineforge::TradeLedger::report_text(*engine, trade_index,
                                                    pineforge::TradeLedger::ReportText::EntryComment);
    } catch (const pineforge::detail::RetiredTradeHistoryRead& error) {
        note_cabi_refusal(s, &error);
        return nullptr;
    } catch (...) {
        return nullptr;
    }
}

PF_API const char* strategy_closed_trade_exit_id(pf_strategy_t s, int trade_index) {
    if (!s) return nullptr;
    const auto* engine = static_cast<const pineforge::BacktestEngine*>(s);
    try {
        if (engine->closed_trade_close_cause(trade_index) < 0) return nullptr;
        return pineforge::TradeLedger::report_text(*engine, trade_index,
                                                    pineforge::TradeLedger::ReportText::ExitId);
    } catch (const pineforge::detail::RetiredTradeHistoryRead& error) {
        note_cabi_refusal(s, &error);
        return nullptr;
    } catch (...) {
        return nullptr;
    }
}

PF_API const char* strategy_closed_trade_exit_comment(pf_strategy_t s, int trade_index) {
    if (!s) return nullptr;
    const auto* engine = static_cast<const pineforge::BacktestEngine*>(s);
    try {
        if (engine->closed_trade_close_cause(trade_index) < 0) return nullptr;
        return pineforge::TradeLedger::report_text(*engine, trade_index,
                                                    pineforge::TradeLedger::ReportText::ExitComment);
    } catch (const pineforge::detail::RetiredTradeHistoryRead& error) {
        note_cabi_refusal(s, &error);
        return nullptr;
    } catch (...) {
        return nullptr;
    }
}

/* ABI v4 live-runtime surface (task 9): why a REPORT-row closed trade
 * exited (BacktestEngine::closed_trade_close_cause, engine_trade_
 * accessors.cpp, has the full derivation order). 0 UNKNOWN (reserved for
 * the documented "no cause" value on a VALID trade -- no live derivation
 * currently produces it), 1 SCRIPT (strategy.close/close_all or a
 * reversal-driven close), 2 BRACKET (a strategy.exit stop/limit/trail/
 * profit/loss leg), 3 MARGIN_CALL, 4 INTRADAY_LOSS_CAP, 5
 * INTRADAY_FILL_CAP, 6 RANGE_END (the still-open position closed at the
 * end of a flag-off run). -1 (final review F7) on a NULL handle OR an
 * out-of-range trade_index -- delegated to the engine method for the
 * latter, matching every sibling indexed accessor's -1-on-bad-index
 * convention (strategy_pending_order_fill_qty/_level_resolved/
 * _effective_levels). */
PF_API int strategy_closed_trade_close_cause(pf_strategy_t s, int trade_index) {
    if (!s) return -1;
    try {
        return static_cast<const pineforge::BacktestEngine*>(s)->closed_trade_close_cause(trade_index);
    } catch (const pineforge::detail::RetiredTradeHistoryRead& error) {
        note_cabi_refusal(s, &error);
        return -1;
    } catch (...) {
        return -1;
    }
}

/* ABI v4 live-runtime surface (task 9): the script-facing position size
 * (strategy.position_size -- signed, freeze-aware) and equity after
 * the most recent run(). strategy_current_equity is initial capital plus
 * realized net profit (strategy.initial_capital + strategy.netprofit) --
 * NOT Pine's strategy.equity, which adds open profit on top of this. NaN
 * on a NULL handle. */
PF_API double strategy_position_size(pf_strategy_t s) {
    if (!s) return std::numeric_limits<double>::quiet_NaN();
    return static_cast<const pineforge::BacktestEngine*>(s)->live_position_size();
}

PF_API double strategy_current_equity(pf_strategy_t s) {
    if (!s) return std::numeric_limits<double>::quiet_NaN();
    return static_cast<const pineforge::BacktestEngine*>(s)->live_current_equity();
}

PF_API double strategy_net_profit_sum(pf_strategy_t s) {
    if (!s) return std::numeric_limits<double>::quiet_NaN();
    return static_cast<const pineforge::BacktestEngine*>(s)->raw_net_profit_sum();
}

PF_API double strategy_report_pointvalue(pf_strategy_t s) {
    if (!s) return std::numeric_limits<double>::quiet_NaN();
    return static_cast<const pineforge::BacktestEngine*>(s)->report_pointvalue();
}

PF_API int strategy_set_trade_totals_fd_v1(pf_strategy_t s, int fd) {
    if (!s) return -1;
    try {
        return static_cast<pineforge::BacktestEngine*>(s)->set_trade_totals_fd_v1(fd);
    } catch (...) {
        return -1;
    }
}

PF_API int strategy_set_report_replay_v1(pf_strategy_t s, const char* path, const char* run_id) {
    try {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)->set_report_replay_v1(path, run_id);
    } catch (const std::exception& error) {
        note_cabi_refusal(s, &error);
        return -1;
    } catch (...) {
        note_cabi_refusal(s, nullptr);
        return -1;
    }
}

/* ABI v4 live-runtime surface (task 9): total SCRIPT bars dispatched by the
 * most recent run() (mirrors pf_report_t::script_bars_processed, including
 * a stream's warmup leg and every realtime tick-driven bar dispatched
 * afterward). -1 on a NULL handle. */
PF_API int64_t strategy_script_bars_processed(pf_strategy_t s) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->script_bars_processed();
}

/* Toggle per-bar trace recording on a live strategy. Default off; the
 * harness flips it on per-strategy via this entry point before running
 * a backtest whose per-bar values it wants to cross-reference against
 * TradingView. */
PF_API void strategy_set_trace_enabled(pf_strategy_t s, int on) {
    pf_cabi_void(s, [&] {
        if (!s) return;
        static_cast<pineforge::BacktestEngine*>(s)->set_trace_enabled(on != 0);
    });
}

/* Returns the most recent run or setter error text; empty when none was
 * recorded. A void setter setup failure survives the next refused start;
 * the following start clears it. The failed setter did not apply its value;
 * retrying the start without reapplying it uses the previous value.
 * The recorded text begins "Error before the first bar: " (or
 * "Error on bar N: " when a bar is being executed).
 * The pointer lasts until an operation
 * replaces or clears the error. Returns NULL only when ``s`` is NULL.
 * The runtime catches all std::exception derivatives inside
 * BacktestEngine::run() so the C ABI never unwinds an exception across
 * the extern "C" boundary; consumers must check this after every run
 * to surface engine-rejected configurations (e.g. script_tf finer than
 * input_tf, request.security TF below the chart TF without a supported
 * lower-TF emulation, missing input_tf when securities are registered).
 */
PF_API const char* strategy_get_last_error(pf_strategy_t s) {
    if (!s) return nullptr;
    const auto& engine = *static_cast<const pineforge::BacktestEngine*>(s);
    if (pineforge::NativeExecutionConsumer::cabi_run_results_release_refused(engine))
        return pineforge::detail::ActiveRunResultsRelease::message;
    return engine.last_error().c_str();
}

/* The stable code of the failure strategy_get_last_error reports, and its
 * arguments as canonical JSON (include/pineforge/run_failure.hpp): "" when the
 * most recent run or setter recorded no failure, NULL only for a NULL handle.
 * Static names and the record's own string: valid until the next run or
 * setter, like the text. */
PF_API const char* strategy_get_last_error_code(pf_strategy_t s) {
    if (!s) return nullptr;
    const auto& engine = *static_cast<const pineforge::BacktestEngine*>(s);
    if (pineforge::NativeExecutionConsumer::cabi_run_results_release_refused(engine))
        return pineforge::run_failure_code_name(pineforge::RunFailureCode::setting_rejected);
    return pineforge::run_failure_code_of(engine);
}

PF_API const char* strategy_get_last_error_args(pf_strategy_t s) {
    if (!s) return nullptr;
    const auto& engine = *static_cast<const pineforge::BacktestEngine*>(s);
    if (pineforge::NativeExecutionConsumer::cabi_run_results_release_refused(engine)) return "{}";
    return pineforge::run_failure_args_of(engine);
}

PF_API const char* strategy_get_run_warnings(pf_strategy_t s) {
    if (!s) return nullptr;
    const char* result = "[{\"args\":{},\"code\":\"run_warnings_unavailable\"}]";
    pf_cabi_void(nullptr, [&] {  // a read-only getter: records nothing on the handle
        result = pineforge::native_run_warnings(
            static_cast<const pineforge::BacktestEngine*>(s));
    });
    return result;
}

PF_API int strategy_write_run_warnings_v1(pf_strategy_t s,
        int (*write)(void* context, const char* text, uint64_t size), void* context) {
    return pineforge::native_write_run_warnings(  // reads only, like the getter above
        static_cast<const pineforge::BacktestEngine*>(s), write, context);
}

PF_API void strategy_set_trade_start_time(pf_strategy_t s, int64_t timestamp_ms) {
    pf_cabi_void(s, [&] {
        if (!s) return;
        static_cast<pineforge::BacktestEngine*>(s)->set_trade_start_time(timestamp_ms);
    });
}

/* Cooperative abort of the run in progress on ``s`` (live runtime: a settle
 * supersedes an in-flight probe). Atomic; consumed by the running loop at its
 * next bar. Cleared once at every public run() entry so a request made
 * while idle is a no-op. The aborted run reports strategy_last_run_status()
 * == 1 and leaves the handle reusable. */
PF_API void strategy_request_abort(pf_strategy_t s) {
    if (!s) return;
    static_cast<pineforge::BacktestEngine*>(s)->request_abort();
}

/* 1 = NOT_COMPLETED (failed/aborted run or void setter failure); -1 = NULL handle.
 * A zero status alone does not prove success: also read strategy_get_last_error
 * and strategy_get_last_error_code, including after a refused start. */
PF_API int strategy_last_run_status(pf_strategy_t s) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->last_run_status();
}

/* Live-runtime tail semantics (spec §3.1): the last bar of the array fed to
 * the next run() is a still-forming bar, not the chart's rightmost
 * historical bar. Default off (on=0): every historical run stays
 * byte-identical to before this flag existed. The mode is the source
 * host's (a virtual seam on the kernel): on a host that models no forming
 * tail bar the call is accepted and inert, as it always was there. */
PF_API void strategy_set_realtime_tail(pf_strategy_t s, int on, int horizon_bars) {
    pf_cabi_void(s, [&] {
        if (!s) return;
        static_cast<pineforge::BacktestEngine*>(s)->set_realtime_tail(on != 0, horizon_bars);
    });
}

/* Live probe tail suppression (spec §3.2): the last script bar of the array
 * fed to the next run() is matched but not calculated -- the kernel settles
 * the resting book against it, and the Pine source host's scheduler
 * publishes it through its suppressed-tail step instead of on_bar (source
 * history and bar_index advance, no range-end row). The host's own
 * bar-close policy is not the script and still runs there, so a margin call
 * due against the forming bar is booked against it. Independent of
 * strategy_set_realtime_tail. Honoured on every batch path (under
 * aggregation, on the last completed script bar); under COOF a fill on the
 * forming bar still recalculates the script there; COOF and the bar
 * magnifier stay gated in live v1 -- see pineforge.h.
 * Default off (on=0): every historical run stays byte-identical to before
 * this flag existed. Like strategy_set_realtime_tail, the mode is the source
 * host's; on a host that models no forming tail bar the call is accepted
 * and inert, as it always was there. */
PF_API void strategy_set_probe_suppress_tail_logic(pf_strategy_t s, int on) {
    pf_cabi_void(s, [&] {
        if (!s) return;
        static_cast<pineforge::BacktestEngine*>(s)->set_probe_suppress_tail_logic(on != 0);
    });
}

/* ABI v4 live-runtime surface (task 4): force the intrabar path order used
 * by every subsequent run() -- 0 AUTO (the unchanged TV-emulator rule), 1
 * HIGH_FIRST (O -> H -> L -> C), 2 LOW_FIRST (O -> L -> H -> C); any other
 * @p mode records a typed setting refusal. A live probe runs the SAME forming
 * bar under both forced orders and keeps only the fills that agree between the two.
 * Persistent configuration, like strategy_set_realtime_tail. The mode is
 * carried by the RUN (NativeRunSpec::path_order, projected at begin), so it
 * takes effect at the next begin rather than mid-run and a stream is not
 * exempt: a confirmed bar pushed through strategy_stream_push_bar is sealed
 * on the same forced waypoint sequence a run() walks. An observed tick
 * (strategy_stream_push_tick) is one price, not a modeled path, so it has no
 * legs to order. Default AUTO (mode=0): every historical run stays
 * byte-identical to before this flag existed. */
PF_API void strategy_set_path_order(pf_strategy_t s, int mode) {
    pf_cabi_void(s, [&] {
        if (!s) return;
        static_cast<pineforge::BacktestEngine*>(s)->set_path_order(mode);
    });
}

/* ABI v4 live-runtime surface (task 4): the dual-entry-stop arbitration
 * decided on the LAST bar the most recent run() dispatched -- a flat
 * position resting one long stop-only ENTRY and one short stop-only ENTRY,
 * both touched on that bar. 0 = None (no such pair was arbitrated on that
 * bar), 1 = LongFirst, 2 = ShortFirst; -1 when @p s is NULL. This is a
 * per-bar snapshot: it survives a later fill or a declined stop-entry
 * admission on the same bar (both of which move the engine's own working
 * arbitration state back to None), so it reports the real decision even for
 * an ordinary process_orders_on_close run with no tail suppression. Only
 * the standard (non-calc_on_order_fills) dispatch path updates this. */
PF_API int strategy_last_bar_dual_entry_path(pf_strategy_t s) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->observe_last_bar_dual_entry_path_v1();
}

/* ABI v4 live-runtime surface (task 6): toggle per-script-bar broker-state
 * hash recording. Default off: pf_report_t::broker_state_hash stays
 * NULL/0-length and every historical run is byte-identical to before this
 * flag existed. */
PF_API void strategy_set_broker_state_hash_recording(pf_strategy_t s, int on) {
    pf_cabi_void(s, [&] {
        if (!s) return;
        static_cast<pineforge::BacktestEngine*>(s)->set_broker_state_hash_recording(on != 0);
    });
}

/* ABI v4 live-runtime surface (task 6): the broker-state hash of the FINAL
 * state after the most recent run(), regardless of whether per-bar
 * recording was enabled. Returns 0 when @p s is NULL, and 0 for a read the
 * selected-window fence refuses (strategy_state_query_status_v1 names it):
 * the C++ path throws that refusal, so it is prechecked here and never
 * unwinds through C. A caller that needs a sealed selected run's terminal
 * witness enables recording before the run and reads the last recorded row.
 * Any other failure of the read (a spilled book that can no longer be read
 * back) also answers 0, never a hash it cut short, and is noted beside the
 * handle for strategy_get_last_error / _code, as the int entry points note a
 * refusal: nothing unwinds through C. */
PF_API uint64_t strategy_broker_state_hash(pf_strategy_t s) {
    if (!s) return 0;
    if (strategy_state_query_status_v1(s) != PF_STATE_QUERY_ALLOWED_V1) return 0;
    try {
        return static_cast<const pineforge::BacktestEngine*>(s)->broker_state_hash();
    } catch (const std::exception& error) {
        note_cabi_refusal(s, &error);
        return 0;
    } catch (...) {
        note_cabi_refusal(s, nullptr);
        return 0;
    }
}

/* The current eligibility of both state queries on @p s (broker-state hash
 * above, stream_state_hash below): the selected-window fence, read in place.
 * NULL is INVALID_HANDLE, a handle whose selected window has sealed is
 * SELECTED_WINDOW_AFTER_SEAL, every other handle is ALLOWED. A pure predicate
 * on the handle: no allocation, no mutation, no host dispatch, and no touch of
 * the last-error slot or the run's first cause. It is also the observable
 * refusal of the report-only terminal-quote writers: strategy_set_syminfo_metadata
 * (below) is void and pf_cabi_void swallows the SelectedWindowQueryAfterSeal the
 * Pine host throws, before any store, for the two quote keys once the selected run
 * has sealed, so a caller reads this status to learn that such a write stored
 * nothing. */
PF_API pf_state_query_status_v1_t strategy_state_query_status_v1(pf_strategy_t s) {
    if (!s) return PF_STATE_QUERY_INVALID_HANDLE_V1;
    return pineforge::native_selected_query_closed(static_cast<const pineforge::BacktestEngine*>(s))
        ? PF_STATE_QUERY_SELECTED_WINDOW_AFTER_SEAL_V1
        : PF_STATE_QUERY_ALLOWED_V1;
}

/* ABI v4 live-runtime surface (task 7, spec 3.6): the resting-order book
 * after the most recent run(), read through the generated POD mirror
 * (pf_pending_order_v1_t, include/pineforge/pending_order_mirror.hpp;
 * fill_pending_order_mirror / pending_order_layout live in the generated
 * src/pending_order_mirror.cpp). Read-only accessors: no historical run
 * changes because a caller read them. */
PF_API int strategy_pending_orders_len(pf_strategy_t s) {
    if (!s) return 0;
    return static_cast<const pineforge::BacktestEngine*>(s)->observe_pending_count_v1();
}

/* Copies min(size_in, sizeof(pf_pending_order_v1_t)) bytes so an older
 * (smaller) or newer (larger) caller struct both work: the first two
 * fields are always struct_version and size. -1 (nothing written) on a
 * NULL handle/out, an out-of-range index, or a size_in too small to hold
 * even that 8-byte header -- a buffer that cannot receive struct_version
 * and size cannot be interpreted by any reader, so it is rejected rather
 * than partially filled. */
PF_API int strategy_pending_order_get(pf_strategy_t s, int index, void* out, size_t size_in) {
    if (!s || !out) return -1;
    if (size_in < offsetof(pf_pending_order_v1_t, size) + sizeof(uint32_t)) return -1;
    const auto* engine = static_cast<const pineforge::BacktestEngine*>(s);
    if (index < 0 || index >= engine->observe_pending_count_v1()) return -1;
    pf_pending_order_v1_t tmp;
    if (engine->observe_pending_copy_v1(index, &tmp) != 0) return -1;
    std::memcpy(out, &tmp, size_in < sizeof(tmp) ? size_in : sizeof(tmp));
    return 0;
}

PF_API const pf_field_desc_t* strategy_pending_order_layout(int* count) {
    return pineforge::pending_order_layout(count);
}

/* ABI v4 live-runtime surface (task 8, spec 3.6): engine-computed derived
 * order values and position scalars -- pure const reads of the engine's own
 * sizing / admission / level-resolution predicates supplied by the native
 * request core plus the source adapter projection. NULL-handle
 * convention of the pf_live group: -1 for an int return, NaN for a double,
 * with nothing written through the out-pointers. */
PF_API int strategy_pending_order_fill_qty(pf_strategy_t s, int index, double fill_price,
                                           double* qty, int* close_only, int* partition) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->observe_probe_fill_qty(
        index, fill_price, qty, close_only, partition);
}

PF_API int strategy_pending_order_level_resolved(pf_strategy_t s, int index) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->observe_pending_level_resolved(index);
}

PF_API int strategy_pending_order_effective_levels(pf_strategy_t s, int index, double* stop,
                                                   double* limit, double* trail_activation) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->observe_pending_effective_levels(
        index, stop, limit, trail_activation);
}

PF_API double strategy_trail_best_price(pf_strategy_t s) {
    if (!s) return std::numeric_limits<double>::quiet_NaN();
    return static_cast<const pineforge::BacktestEngine*>(s)->trail_best_price();
}

/* NaN when @p s is NULL, the position is flat or its lots add up to 0 (the
 * engine keeps position_entry_price_ at 0 there; a live reader must not
 * mistake that for a price), otherwise the volume-weighted average entry price. */
PF_API double strategy_position_avg_price(pf_strategy_t s) {
    if (!s) return std::numeric_limits<double>::quiet_NaN();
    const auto* engine = static_cast<const pineforge::BacktestEngine*>(s);
    if (engine->position_cycle_seq() == 0 || engine->live_position_size() == 0.0)
        return std::numeric_limits<double>::quiet_NaN();
    return engine->position_avg_price();
}

/* -1 when @p s is NULL; 0 when flat; otherwise the live position cycle id. */
PF_API int64_t strategy_position_cycle_seq(pf_strategy_t s) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->position_cycle_seq();
}

PF_API int strategy_stream_begin(pf_strategy_t s,
                                 const pf_bar_t* warmup_bars,
                                 int n_warmup,
                                 const char* input_tf,
                                 const char* script_tf) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        auto* engine = static_cast<pineforge::BacktestEngine*>(s);
        if (n_warmup < 0 || (n_warmup > 0 && !warmup_bars)) {
            // Preserve the engine's diagnostic and lifecycle contract without
            // reading malformed C input or allocating an input array.
            return engine->stream_begin(nullptr, n_warmup,
                input_tf ? std::string(input_tf) : std::string(),
                script_tf ? std::string(script_tf) : std::string()) ? 0 : -1;
        }
        // pf_bar_t and Bar have identical size and field offsets (pinned
        // above). Pass the warmup straight through: a Pine scheduler makes
        // the one owning stream copy before returning from its begin hook.
        // A temporary vector here used to keep two whole warmup arrays live.
        // The caller's span is needed only for this synchronous begin call;
        // realtime callbacks read the scheduler's owned warmup afterwards.
        return engine->stream_begin(
            reinterpret_cast<const pineforge::Bar*>(warmup_bars), n_warmup,
            input_tf ? std::string(input_tf) : std::string(),
            script_tf ? std::string(script_tf) : std::string()) ? 0 : -1;
    });
}

PF_API int strategy_stream_api_version(void) { return 1; }

PF_API int strategy_stream_push_bar(pf_strategy_t s, const pf_bar_t* bar) {
    return pf_cabi_int(s, [&] {
        if (!s || !bar) return -1;
        const pineforge::Bar native{bar->open, bar->high, bar->low,
                                     bar->close, bar->volume, bar->timestamp};
        return static_cast<pineforge::BacktestEngine*>(s)->stream_push_bar(native) ? 0 : -1;
    });
}

PF_API int strategy_stream_order_actions_len(pf_strategy_t s) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->stream_order_actions_len();
}

PF_API int strategy_stream_order_action_get(pf_strategy_t s, int index,
                                            pf_stream_order_action_t* out) {
    if (!s || !out || index < 0) return -1;
    const auto* engine = static_cast<const pineforge::BacktestEngine*>(s);
    if (index >= engine->stream_order_actions_len()) return -1;
    return pf_cabi_int(s, [&] {
        *out = engine->stream_order_action_view(static_cast<std::size_t>(index));
        return 0;
    });
}

PF_API void strategy_stream_order_actions_clear(pf_strategy_t s) {
    if (s) static_cast<pineforge::BacktestEngine*>(s)->stream_order_actions_clear();
}

/* Returns 0 for NULL and for a read the selected-window fence refuses, the
 * same precheck as strategy_broker_state_hash: the refusal is a C++ exception
 * and never crosses this boundary. A broker-state row is not a stream-token
 * value, so a refused read of this token leaves no recorded witness. The
 * token folds broker_state_hash(), so a failed read of the spilled book
 * answers 0 here too, noted as strategy_broker_state_hash notes it. */
PF_API uint64_t strategy_stream_state_hash(pf_strategy_t s) {
    if (!s) return 0;
    if (strategy_state_query_status_v1(s) != PF_STATE_QUERY_ALLOWED_V1) return 0;
    try {
        return static_cast<const pineforge::BacktestEngine*>(s)->stream_state_hash();
    } catch (const std::exception& error) {
        note_cabi_refusal(s, &error);
        return 0;
    } catch (...) {
        note_cabi_refusal(s, nullptr);
        return 0;
    }
}

PF_API int strategy_stream_push_tick(pf_strategy_t s,
                                     const pf_trade_tick_t* tick) {
    return pf_cabi_int(s, [&] {
        if (!s || !tick) return -1;
        const pineforge::TradeTick native{tick->timestamp, tick->sequence,
                                           tick->price, tick->quantity};
        return static_cast<pineforge::BacktestEngine*>(s)->stream_push_tick(native)
            ? 0
            : -1;
    });
}

PF_API int strategy_stream_push_calculation(pf_strategy_t s, double price, int64_t timestamp_ms) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)
            ->stream_push_calculation(price, timestamp_ms) ? 0 : -1;
    });
}

PF_API int strategy_stream_push_ticks(pf_strategy_t s,
                                      const pf_trade_tick_t* ticks,
                                      int n) {
    return pf_cabi_int(s, [&] {
        if (!s || n < 0 || (n > 0 && !ticks)) return -1;
        auto* engine = static_cast<pineforge::BacktestEngine*>(s);
        return engine->stream_push_c_ticks(ticks, n) ? 0 : -1;
    });
}

PF_API int strategy_stream_advance_time(pf_strategy_t s, int64_t timestamp_ms) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)
            ->stream_advance_time(timestamp_ms) ? 0 : -1;
    });
}

PF_API int strategy_stream_end(pf_strategy_t s, int finalize_partial_input_bar) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)
            ->stream_end(finalize_partial_input_bar != 0) ? 0 : -1;
    });
}

PF_API int strategy_stream_fill_report(pf_strategy_t s, pf_report_t* out) {
    return pf_cabi_int(s, [&] {
        if (!s || !out) return -1;
        pineforge::native_stream_snapshot_report(
            static_cast<pineforge::BacktestEngine*>(s), reinterpret_cast<pineforge::ReportC*>(out));
        return 0;
    });
}

/* Override the chart TZ for ``hour``/``minute``/``dayofweek``/etc. See
 * pineforge.h docstring; NULL or empty are normalised to the legacy UTC
 * fast path. */
PF_API void strategy_set_chart_timezone(pf_strategy_t s, const char* tz) {
    pf_cabi_void(s, [&] {
        if (!s) return;
        static_cast<pineforge::BacktestEngine*>(s)->set_chart_timezone(
            tz ? std::string(tz) : std::string());
    });
}

/* Plumb the symbol's exchange timezone / session string from the data feed
 * into syminfo_ (feeds session.ismarket / time(session)). NULL is ignored. */
PF_API void strategy_set_syminfo_timezone(pf_strategy_t s, const char* tz) {
    pf_cabi_void(s, [&] {
        if (!s || !tz) return;
        static_cast<pineforge::BacktestEngine*>(s)->set_syminfo_timezone(std::string(tz));
    });
}

PF_API void strategy_set_syminfo_session(pf_strategy_t s, const char* session) {
    pf_cabi_void(s, [&] {
        if (!s || !session) return;
        static_cast<pineforge::BacktestEngine*>(s)->set_syminfo_session(std::string(session));
    });
}

/* Plumb the instrument class (syminfo.type: "forex" / "stock" / "crypto" /
 * "futures" / ...) into syminfo_. Defaults to "crypto"; NULL/empty ignored. */
PF_API void strategy_set_syminfo_type(pf_strategy_t s, const char* type) {
    pf_cabi_void(s, [&] {
        if (!s || !type) return;
        static_cast<pineforge::BacktestEngine*>(s)->set_syminfo_type(std::string(type));
    });
}

/* Generic string-member injection (ticker / tickerid / currency /
 * basecurrency / description / country / volumetype / type / session_kind /
 * regular_hours / extended_hours / pro_name, or a name for the script alone).
 * Returns 0 when set, -1 for a NULL handle, an invalid value or a name that the
 * host has no text for. The name of a setting that an earlier version took
 * also refuses the next run. */
PF_API int strategy_set_syminfo_string(pf_strategy_t s, const char* key,
                                       const char* value) {
    return pf_cabi_int(s, [&] {
        if (!s || !key || !value) return -1;
        auto* engine = static_cast<pineforge::BacktestEngine*>(s);
        try {
            return engine->set_syminfo_string(std::string(key), std::string(value)) ? 0 : -1;
        } catch (const pineforge::coded<std::invalid_argument>& refused) {
            if (refused.run_failure_code() != pineforge::RunFailureCode::setting_rejected) throw;
            pineforge::native_latch_void_setter_refusal(engine, &refused);
            return -1;
        }
    });
}

PF_API int strategy_add_syminfo_session_correction(pf_strategy_t s, int32_t yyyymmdd, const char* session) {
    return pf_cabi_int(s, [&] {
        if (!s || !session) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)->add_session_correction(
                   yyyymmdd, session) ? 0 : -1;
    });
}

PF_API int strategy_add_syminfo_session_holiday(pf_strategy_t s, int32_t yyyymmdd) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)->add_session_holiday(yyyymmdd) ? 0 : -1;
    });
}

/* Inject the instrument tick size (syminfo.mintick). Drives the directional
 * stop-entry snap (long ceil / short floor) and slippage = N*mintick economics.
 * Defaults to 0.01 (crypto/equity); set per-instrument (e.g. 0.25 for ES,
 * 0.00001 for FX). Non-positive and NaN values record a typed refusal. */
PF_API void strategy_set_syminfo_mintick(pf_strategy_t s, double mintick) {
    pf_cabi_void(s, [&] {
        if (!s) return;
        static_cast<pineforge::BacktestEngine*>(s)->set_syminfo_mintick(mintick);
    });
}

/* Install the instrument's price-banded tick table (issue #1189):
 * n_thresholds ascending thresholds and n_thresholds + 1 ticks, the tick below
 * each threshold and then the tick at and above the last. Zero thresholds
 * removes the table. Returns 0, or -1 for a NULL handle or a table the engine
 * cannot read, which records the typed refusal beside the handle. */
PF_API int strategy_set_syminfo_tick_table(pf_strategy_t s, const double* thresholds,
                                           const double* ticks, int n_thresholds) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        static_cast<pineforge::BacktestEngine*>(s)->set_price_tick_table(
            thresholds, ticks, n_thresholds);
        return 0;
    });
}

/* Inject the instrument point value (syminfo.pointvalue) — the $ per point per
 * contract multiplier applied to realized PnL and MFE/MAE. Defaults to 1.0
 * (crypto/equity); set per-instrument (e.g. 50 for ES). Non-positive and NaN
 * values record a typed refusal. */
PF_API void strategy_set_syminfo_pointvalue(pf_strategy_t s, double pointvalue) {
    pf_cabi_void(s, [&] {
        if (!s) return;
        static_cast<pineforge::BacktestEngine*>(s)->set_syminfo_pointvalue(pointvalue);
    });
}

/* Inject a fundamental/exchange metadata value (shares_outstanding_total,
 * recommendations_*, target_price_*, …) by Pine member name. Without an
 * injection the corresponding syminfo.* read returns na. NULL key ignored.
 * After a selected window's run has sealed, the Pine host refuses its two
 * report-only quote keys (report_terminal_quote_time_ms, report_terminal_quote_close)
 * by throwing SelectedWindowQueryAfterSeal before any store; this export keeps its
 * void signature, swallows that exception and records nothing, and the refusal is
 * observed through strategy_state_query_status_v1 (above). Other exceptions record
 * a typed run failure beside the handle. */
PF_API void strategy_set_syminfo_metadata(pf_strategy_t s, const char* key,
                                          double value) {
    pf_cabi_void(s, [&] {
        if (!s || !key) return;
        static_cast<pineforge::BacktestEngine*>(s)->set_syminfo_metadata(
            std::string(key), value);
    });
}

PF_API int strategy_set_account_currency_fx_series(
        pf_strategy_t s, const int64_t* effective_from_ms,
        const double* account_per_quote, int n) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)
                       ->set_account_currency_fx_series(
                           effective_from_ms, account_per_quote, n)
            ? 0 : -1;
    });
}

#ifdef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
PF_API int strategy_set_aux_security_feed(pf_strategy_t s,
                                          const pf_bar_t* bars,
                                          int n,
                                          const char* input_tf) {
    return pf_cabi_int(s, [&] {
        if (!s || n < 0 || (n > 0 && (!bars || !input_tf))) return -1;
        const auto* native = reinterpret_cast<const pineforge::Bar*>(bars);
        return static_cast<pineforge::BacktestEngine*>(s)
                       ->set_aux_security_feed(
                           native, n,
                           input_tf ? std::string(input_tf) : std::string())
            ? 0 : -1;
    });
}
#endif

#ifdef PINEFORGE_HAS_AUX_SECURITY_FINER_FEED_V1
PF_API int strategy_set_aux_security_finer_feed(pf_strategy_t s,
                                                const pf_bar_t* bars,
                                                int n,
                                                const char* input_tf) {
    return pf_cabi_int(s, [&] {
        if (!s || n < 0 || (n > 0 && (!bars || !input_tf))) return -1;
        const auto* native = reinterpret_cast<const pineforge::Bar*>(bars);
        return static_cast<pineforge::BacktestEngine*>(s)
                       ->set_aux_security_finer_feed(
                           native, n,
                           input_tf ? std::string(input_tf) : std::string())
            ? 0 : -1;
    });
}
#endif

#ifdef PINEFORGE_HAS_NATIVE_SECURITY_FEED_V1
PF_API int strategy_set_native_security_feed(pf_strategy_t s,
                                             const char* timeframe,
                                             const pf_bar_t* bars,
                                             int n) {
    return pf_cabi_int(s, [&] {
        if (!s || !timeframe || n < 0 || (n > 0 && !bars)) return -1;
        const auto* native = reinterpret_cast<const pineforge::Bar*>(bars);
        return static_cast<pineforge::BacktestEngine*>(s)
                       ->set_native_security_feed(std::string(timeframe), native, n)
            ? 0 : -1;
    });
}
#endif

/* See PF_ABI_VERSION doc in pineforge.h. */
PF_API int pf_abi_version(void) { return PF_ABI_VERSION; }

/* Use the C ABI's empty string for an unavailable build SHA. */
PF_API pf_version_t pf_version_get(void) {
    pf_version_t v;
    v.major      = PINEFORGE_VERSION_MAJOR;
    v.minor      = PINEFORGE_VERSION_MINOR;
    v.patch      = PINEFORGE_VERSION_PATCH;
    v.commit_sha = std::strcmp(PINEFORGE_GIT_SHA, "unknown") == 0 ? "" : PINEFORGE_GIT_SHA;
    return v;
}

PF_API const char* pf_version_string(void) {
    return PINEFORGE_VERSION_FULL;
}

static_assert(sizeof(pf_native_run_spec_v1) >= sizeof(uint32_t) + sizeof(const char*),
              "pf_native_run_spec_v1 must carry struct_size and string pointers");
static_assert(offsetof(pf_native_run_spec_v1, limit_fill_penetration_ticks)
                  == offsetof(pf_native_run_spec_v1, max_open_lots) + sizeof(uint64_t),
              "pf_native_run_spec_v1::limit_fill_penetration_ticks must be appended immediately after max_open_lots");

PF_API int strategy_execution_contract(pf_strategy_t s) {
    try {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)->execution_contract();
    } catch (...) {
        return -1;
    }
}

PF_API double strategy_initial_capital(pf_strategy_t s) {
    try {
        if (!s) return std::numeric_limits<double>::quiet_NaN();
        return static_cast<const pineforge::BacktestEngine*>(s)->initial_capital();
    } catch (...) {
        return std::numeric_limits<double>::quiet_NaN();
    }
}

PF_API int strategy_configure_native_v1(pf_strategy_t s, const pf_native_run_spec_v1* spec) {
    try {
        if (!s) return -1;
        auto* engine = static_cast<pineforge::BacktestEngine*>(s);
        if (!engine->native_bound()) return -1;
        auto* host = dynamic_cast<pineforge::NativeStrategyHost*>(engine);
        if (!host) return -1;
        pineforge::clear_native_c_host_refusal_error(engine);
        if (!spec) return -1;
        constexpr uint32_t kV1LegacySize =
            static_cast<uint32_t>(offsetof(pf_native_run_spec_v1, limit_fill_penetration_ticks));
        constexpr uint32_t kV1CurrentSize =
            static_cast<uint32_t>(sizeof(pf_native_run_spec_v1));
        if (spec->struct_size != kV1LegacySize && spec->struct_size != kV1CurrentSize
            && spec->struct_size != offsetof(pf_native_run_spec_v1, country)) return -1;
        if (pineforge::native_c_host_in_postrun_hook_frame(engine)) return -1;
        /* A reentrant configure must be refused at the C layer. The C++
         * configure contract would latch a Running host Failed, changing the
         * run from inside a hook that only asked for an invalid operation. */
        const auto state = host->native_state();
        /* Ready misuse keeps its established kernel Contract latch. */
        if (state.kind == pineforge::NativeLifecycleKind::Running
            || (state.kind == pineforge::NativeLifecycleKind::Failed
                && state.failure.code != pineforge::NativeFailureCode::Aborted)) {
            return -1;
        }
        const auto require = [](const char* p) -> const char* {
            return p ? p : "";
        };
        if (!spec->session_key || !spec->input_tf || !spec->script_tf || !spec->ticker
            || !spec->tickerid || !spec->type || !spec->currency || !spec->basecurrency
            || !spec->description || !spec->volumetype || !spec->timezone
            || !spec->session || !spec->chart_timezone) {
            return -1;
        }
        if (spec->optional_mask & ~0xfu) return -1;
        pineforge::NativeRunSpec cpp;
        cpp.identity.session_key = require(spec->session_key);
        cpp.identity.run_number = spec->run_number;
        cpp.input_tf = require(spec->input_tf);
        cpp.script_tf = require(spec->script_tf);
        cpp.ticker = require(spec->ticker);
        cpp.tickerid = require(spec->tickerid);
        cpp.type = require(spec->type);
        cpp.currency = require(spec->currency);
        cpp.basecurrency = require(spec->basecurrency);
        cpp.description = require(spec->description);
        if (!pineforge::copy_native_symbol_metadata(*spec, cpp)) return -1;
        cpp.volumetype = require(spec->volumetype);
        cpp.timezone = require(spec->timezone);
        cpp.session = require(spec->session);
        cpp.chart_timezone = require(spec->chart_timezone);
        cpp.initial_capital = spec->initial_capital;
        cpp.point_value = spec->point_value;
        cpp.account_fx = spec->account_fx;
        cpp.price_tick = spec->price_tick;
        cpp.slippage_ticks = spec->slippage_ticks;
        cpp.fee_kind = static_cast<pineforge::NativeFeeKind>(spec->fee_kind);
        cpp.fee_value = spec->fee_value;
        cpp.close_execution = static_cast<pineforge::NativeCloseExecution>(spec->close_execution);
        cpp.allowed_open_directions =
            static_cast<pineforge::NativeOpenDirections>(spec->allowed_open_directions);
        if (spec->optional_mask & 1u) cpp.quantity_grid = spec->quantity_grid;
        if (spec->optional_mask & 2u) cpp.max_abs_units = spec->max_abs_units;
        if (spec->optional_mask & 4u) cpp.initial_margin_fraction = spec->initial_margin_fraction;
        if (spec->optional_mask & 8u) cpp.max_open_lots = spec->max_open_lots;
        if (spec->struct_size != kV1LegacySize) {
            cpp.limit_fill_penetration_ticks = spec->limit_fill_penetration_ticks;
        }
        // V19-B: the v1 base specification predates the retention word, so its
        // caller keeps the record it was published with (every event, readable
        // after the run); pf_native_run_spec_ext_v1's retention tail chooses.
        cpp.event_retention = pineforge::NativeEventRetention::Full;
        const auto result = host->configure_native(cpp);
        return result.status == pineforge::NativeSetupStatus::Applied ? 0 : -1;
    } catch (...) {
        return -1;
    }
}

PF_API int strategy_configure_native_fx_curve_v1(
        pf_strategy_t s, const pf_native_fx_curve_v1* curve) {
    return configure_native_fx_curve_cabi(s, curve, nullptr, nullptr);
}

PF_API int strategy_configure_native_fx_curve_ext_v1(
        pf_strategy_t s, const pf_native_fx_curve_v1* curve,
        pf_native_fx_curve_error_t* error, uint64_t* index) {
    return configure_native_fx_curve_cabi(s, curve, error, index);
}

/* Another symbol's data for request.security (lane XSYM-D): the four doors
 * of a source host, reached through BacktestEngine's virtuals so this kernel
 * unit names no source-layer type. A host with no source layer answers -1. */
#ifdef PINEFORGE_HAS_SYMBOL_FEED_V1
PF_API int strategy_set_symbol_feed(pf_strategy_t s, const char* key, const char* timeframe,
                                    const pf_bar_t* bars, const int64_t* close_ms, int n) {
    return pf_cabi_int(s, [&] {
        if (!s || !key || !timeframe || n < 0 || (n > 0 && (!bars || !close_ms))) return -1;
        const auto* native = reinterpret_cast<const pineforge::Bar*>(bars);
        return static_cast<pineforge::BacktestEngine*>(s)
                       ->set_symbol_feed(std::string(key), std::string(timeframe), native,
                                         close_ms, n)
            ? 0 : -1;
    });
}
#endif

#ifdef PINEFORGE_HAS_SYMBOL_FEED_COLUMN_V1
PF_API int strategy_set_symbol_feed_column(pf_strategy_t s, const char* key,
                                           const char* timeframe, const char* name,
                                           const double* values, int n) {
    return pf_cabi_int(s, [&] {
        if (!s || !key || !timeframe || !name || n < 0 || (n > 0 && !values)) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)
                       ->set_symbol_feed_column(std::string(key), std::string(timeframe),
                                                std::string(name), values, n)
            ? 0 : -1;
    });
}
#endif

#ifdef PINEFORGE_HAS_SYMBOL_FACTS_V1
PF_API int strategy_set_symbol_facts(pf_strategy_t s, const char* key, const char* field,
                                     const char* value) {
    return pf_cabi_int(s, [&] {
        if (!s || !key || !field || !value) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)
                       ->set_symbol_facts(std::string(key), std::string(field),
                                          std::string(value))
            ? 0 : -1;
    });
}
#endif

#ifdef PINEFORGE_HAS_RECORDED_SERIES_V1
PF_API int strategy_set_recorded_series(pf_strategy_t s, const char* key,
                                        const int64_t* chart_open_ms, const double* values,
                                        int n) {
    return pf_cabi_int(s, [&] {
        if (!s || !key || n < 0 || (n > 0 && (!chart_open_ms || !values))) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)
                       ->set_recorded_series(std::string(key), chart_open_ms, values, n)
            ? 0 : -1;
    });
}
#endif

#ifdef PINEFORGE_HAS_CHART_BARS_V1
PF_API int strategy_set_chart_bars(pf_strategy_t s, const pf_bar_t* bars, int n) {
    return pf_cabi_int(s, [&] {
        if (!s || n < 0 || (n > 0 && !bars)) return -1;
        const auto* native = reinterpret_cast<const pineforge::Bar*>(bars);
        return static_cast<pineforge::BacktestEngine*>(s)->set_chart_bars(native, n) ? 0 : -1;
    });
}
#endif

/* Recorded outputs (group pf_outputs, docs/outputs.md): the readers of the
 * record BacktestEngine keeps, and its switch. The event copy is size
 * prefixed like strategy_pending_order_get: min(size_in, sizeof) bytes, and a
 * size_in below the 8-byte header is refused. */
static_assert(offsetof(pf_output_event_v1_t, size) == 4,
              "pf_output_event_v1_t: size follows struct_version");
static_assert(offsetof(pf_output_event_v1_t, sequence) == 8
                  && offsetof(pf_output_event_v1_t, value) == 56
                  && offsetof(pf_output_event_v1_t, message_hash64) == 64,
              "pf_output_event_v1_t: every 8-byte field at a multiple of 8");
static_assert(offsetof(pf_output_event_v1_t, message) == 72,
              "pf_output_event_v1_t: a 72-byte prefix before the one pointer");
#if UINTPTR_MAX == UINT64_MAX
static_assert(sizeof(pf_output_event_v1_t) == 80, "pf_output_event_v1_t is 80 bytes on 64-bit");
#endif
static_assert(static_cast<int>(pineforge::NativeRunPhase::Batch) == PF_OUTPUT_PHASE_BATCH
                  && static_cast<int>(pineforge::NativeRunPhase::Warmup) == PF_OUTPUT_PHASE_WARMUP
                  && static_cast<int>(pineforge::NativeRunPhase::Realtime)
                         == PF_OUTPUT_PHASE_REALTIME,
              "pf_output_phase_t mirrors NativeRunPhase");

PF_API int strategy_outputs_set_enabled(pf_strategy_t s, int on) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)->set_outputs_enabled(on != 0) ? 0 : -1;
    });
}

PF_API int strategy_outputs_series_count(pf_strategy_t s) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->output_series_count();
}

PF_API int64_t strategy_outputs_bars_len(pf_strategy_t s) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->output_bars_len();
}

PF_API int strategy_outputs_bar_times_copy(pf_strategy_t s, int64_t from_bar, int64_t* open_ms,
                                           int64_t* close_ms, int64_t capacity,
                                           int64_t* written) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<const pineforge::BacktestEngine*>(s)->output_bar_times_copy(
                   from_bar, open_ms, close_ms, capacity, written)
            ? 0 : -1;
    });
}

PF_API int strategy_outputs_series_copy(pf_strategy_t s, int series, int64_t from_bar,
                                        double* out, int64_t capacity, int64_t* written) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<const pineforge::BacktestEngine*>(s)->output_series_copy(
                   series, from_bar, out, capacity, written)
            ? 0 : -1;
    });
}

PF_API int strategy_outputs_events_len(pf_strategy_t s) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->output_events_len();
}

PF_API int strategy_outputs_event_get(pf_strategy_t s, int index, void* out, size_t size_in) {
    if (!s || !out) return -1;
    if (size_in < offsetof(pf_output_event_v1_t, size) + sizeof(uint32_t)) return -1;
    return pf_cabi_int(s, [&] {
        pineforge::BacktestEngine::OutputEvent event;
        std::string_view message;
        if (!static_cast<const pineforge::BacktestEngine*>(s)->output_event_view(index,event,message))
            return -1;
        pf_output_event_v1_t tmp;
        std::memset(&tmp, 0, sizeof(tmp));
        tmp.struct_version = 1;
        tmp.size = static_cast<uint32_t>(sizeof(tmp));
        tmp.sequence = event.sequence;
        tmp.output_index = event.output_index;
        tmp.bar_index = event.bar_index;
        tmp.bar_open_ms = event.bar_open_ms;
        tmp.bar_close_ms = event.bar_close_ms;
        tmp.ordinal_in_bar = event.ordinal_in_bar;
        tmp.phase = event.phase;
        tmp.confirmed = event.confirmed;
        tmp.value = event.value;
        tmp.message_hash64 = event.message_hash64;
        tmp.message = event.has_message ? message.data() : nullptr;
        std::memcpy(out, &tmp, size_in < sizeof(tmp) ? size_in : sizeof(tmp));
        return 0;
    });
}

PF_API void strategy_outputs_events_clear(pf_strategy_t s) {
    pf_cabi_void(s, [&] {
        if (s) static_cast<pineforge::BacktestEngine*>(s)->output_events_clear();
    });
}

PF_API int strategy_outputs_constants_copy(pf_strategy_t s, double* out, int capacity) {
    return pf_cabi_int(s, [&] {
        if (!s || capacity < 0 || (capacity > 0 && !out)) return -1;
        const auto* engine = static_cast<const pineforge::BacktestEngine*>(s);
        const int n = engine->output_constants_count();
        for (int i = 0; i < capacity && i < n; ++i) out[i] = engine->output_constant_value(i);
        return n;
    });
}

/* Execution observer and selected window, version 1 (execution_observer.h and
 * selected_window.h). Natural alignment, fixed-width scalars, no packing. The
 * sizes are the frozen LP64 numbers, and the observer descriptor holds two
 * pointers, so these pins apply to 64-bit-pointer builds only. They pin the
 * installed layouts and change none: a header edit that moves a size or an
 * offset fails this build. */
#if UINTPTR_MAX == UINT64_MAX
static_assert(sizeof(pf_execution_boundary_v1) == 24, "pf_execution_boundary_v1 size moved");
static_assert(sizeof(pf_boundary_receipt_v1) == 32, "pf_boundary_receipt_v1 size moved");
static_assert(sizeof(pf_execution_observer_v1) == 24, "pf_execution_observer_v1 size moved");
static_assert(sizeof(pf_execution_observation_v1) == 48, "pf_execution_observation_v1 size moved");
static_assert(sizeof(pf_selected_window_config_v1) == 24, "pf_selected_window_config_v1 size moved");
static_assert(sizeof(pf_selected_window_counts_v1) == 80, "pf_selected_window_counts_v1 size moved");
static_assert(offsetof(pf_execution_boundary_v1, run_generation) == 8
                  && offsetof(pf_execution_boundary_v1, attempt_serial) == 16,
              "pf_execution_boundary_v1 field offset moved");
static_assert(offsetof(pf_boundary_receipt_v1, run_generation) == 8
                  && offsetof(pf_boundary_receipt_v1, frame_bytes) == 16
                  && offsetof(pf_boundary_receipt_v1, handed_bytes) == 20
                  && offsetof(pf_boundary_receipt_v1, export_requested) == 24
                  && offsetof(pf_boundary_receipt_v1, reserved) == 28,
              "pf_boundary_receipt_v1 field offset moved");
static_assert(offsetof(pf_execution_observer_v1, context) == 8
                  && offsetof(pf_execution_observer_v1, before_results) == 16,
              "pf_execution_observer_v1 field offset moved");
static_assert(offsetof(pf_execution_observation_v1, run_generation) == 8
                  && offsetof(pf_execution_observation_v1, attempt_serial) == 16
                  && offsetof(pf_execution_observation_v1, attempt_generation) == 24
                  && offsetof(pf_execution_observation_v1, phase) == 32
                  && offsetof(pf_execution_observation_v1, fault_stage) == 36
                  && offsetof(pf_execution_observation_v1, attempt_outcome) == 40
                  && offsetof(pf_execution_observation_v1, boundary_delivered) == 44,
              "pf_execution_observation_v1 field offset moved");
static_assert(offsetof(pf_selected_window_config_v1, start_ms) == 8
                  && offsetof(pf_selected_window_config_v1, end_ms) == 16,
              "pf_selected_window_config_v1 field offset moved");
static_assert(offsetof(pf_selected_window_counts_v1, run_generation) == 8
                  && offsetof(pf_selected_window_counts_v1, attempt_serial) == 16
                  && offsetof(pf_selected_window_counts_v1, attempt_generation) == 24
                  && offsetof(pf_selected_window_counts_v1, fed_input_bars) == 32
                  && offsetof(pf_selected_window_counts_v1, fed_script_bars) == 40
                  && offsetof(pf_selected_window_counts_v1, preroll_input_bars) == 48
                  && offsetof(pf_selected_window_counts_v1, preroll_script_bars) == 56
                  && offsetof(pf_selected_window_counts_v1, window_input_bars) == 64
                  && offsetof(pf_selected_window_counts_v1, window_script_bars) == 72,
              "pf_selected_window_counts_v1 field offset moved");
#endif

/* The version getters return 1. Every other export below hands its opaque
 * handle to one private bridge, declared at the top of this file, and returns
 * the bridge's code. The bridge owns every null, size, version and state check
 * and the transactional output, so these exports validate, allocate, catch and
 * relabel nothing and keep no state of their own. */
PF_API uint32_t pf_execution_observer_version(void) { return 1; }

PF_API int strategy_set_execution_observer_v1(
        pf_strategy_t s, const pf_execution_observer_v1* observer) {
    return pineforge::native_set_execution_observer_v1(
        static_cast<pineforge::BacktestEngine*>(s), observer);
}

PF_API int strategy_execution_observation_v1(
        pf_strategy_t s, pf_execution_observation_v1* out) {
    return pineforge::native_execution_observation_v1(
        static_cast<const pineforge::BacktestEngine*>(s), out);
}

PF_API uint32_t pf_selected_window_version(void) { return 1; }

PF_API int strategy_set_selected_window_v1(
        pf_strategy_t s, const pf_selected_window_config_v1* config) {
    return pineforge::native_set_selected_window_v1(
        static_cast<pineforge::BacktestEngine*>(s), config);
}

PF_API int strategy_selected_window_counts_v1(
        pf_strategy_t s, pf_selected_window_counts_v1* out) {
    return pineforge::native_selected_window_counts_v1(
        static_cast<const pineforge::BacktestEngine*>(s), out);
}

PF_API int strategy_set_symbol_feed_borrowed_v1(
        pf_strategy_t s, const char* key, const char* timeframe,
        const pf_bar_t* bars, const int64_t* close_ms, int n) {
    return pf_cabi_int(s, [&] {
        if (!s || !key || !timeframe || n < 0 || (n > 0 && (!bars || !close_ms))) return -1;
        const auto* native = reinterpret_cast<const pineforge::Bar*>(bars);
        return static_cast<pineforge::BacktestEngine*>(s)
                       ->set_symbol_feed_borrowed(std::string(key), std::string(timeframe),
                                                   native, close_ms, n)
            ? 0 : -1;
    });
}

PF_API int strategy_set_aux_security_feed_borrowed_v1(
        pf_strategy_t s, const pf_bar_t* bars, int n, const char* input_tf) {
    return pf_cabi_int(s, [&] {
        if (!s || n < 0 || (n > 0 && (!bars || !input_tf))) return -1;
        const auto* native = reinterpret_cast<const pineforge::Bar*>(bars);
        return static_cast<pineforge::BacktestEngine*>(s)
                       ->set_aux_security_feed_borrowed(
                           native, n,
                           input_tf ? std::string(input_tf) : std::string())
            ? 0 : -1;
    });
}

} /* extern "C" */

// Additive report sink ABI. The declarations are frozen.
#include <pineforge/report_sink.h>

extern "C" {

PF_API uint32_t pf_report_sink_version(void) { return 1; }

PF_API int pf_report_scratch_arena_stats(uint64_t* high_water_bytes, uint64_t* arena_bytes) {
    if (!high_water_bytes || !arena_bytes || high_water_bytes == arena_bytes) return -1;
    try {
        const auto* arena = pineforge::detail::ScratchArena::attached();
        const auto stats = arena ? arena->stats() : pineforge::detail::ScratchArenaStats{};
        *high_water_bytes = stats.high_water;
        *arena_bytes = stats.bytes_supplied;
        return 0;
    } catch (...) {
        return -1;
    }
}

PF_API int pf_report_cache_stats(pf_strategy_t s, uint64_t* resident_bytes,
                                 uint64_t* allocation_bypass_count) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->report_cache_stats(
        resident_bytes, allocation_bypass_count);
}

PF_API int strategy_require_report_scratch_arena_v1(pf_strategy_t s) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        pineforge::detail::ScratchArena::attach_from_environment();
        const auto* arena = pineforge::detail::ScratchArena::attached();
        // Admission requires sealed backing independently of the caller's environment.
        // Use the retained backend even if inherited fd 5 has since been rebound.
        // Sealed memfds exist on Linux only (tests/test_scratch_arena_jailed_seals.cpp);
        // elsewhere the jailed arena stays an ordinary file, as test_report_sink_jail_write builds it.
#if defined(__linux__)
        const bool sealed = arena
            && arena->stats().backend == pineforge::detail::ScratchArenaBackend::sealed_memfd;
#else
        const bool sealed = arena != nullptr;
#endif
        if (!sealed)
            throw pineforge::detail::ReportScratchIoError(EINVAL, "scratch arena admission",
                {{"reason", "arena_backing"}});
        return 0;
    });
}

PF_API int strategy_report_sink_diagnostics_v1(
        pf_strategy_t s, pf_report_sink_diagnostics_v1* out) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->report_sink_diagnostics_v1(out);
}

PF_API int strategy_set_report_sink_v1(pf_strategy_t s, const pf_report_sink_v1* sink) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)->set_report_sink_v1(sink);
    });
}

PF_API int strategy_report_sink_receipt_v1(pf_strategy_t s, pf_report_sink_receipt_v1* out) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->report_sink_receipt_v1(out);
}

PF_API int strategy_report_sink_summary_v1(pf_strategy_t s, pf_report_sink_summary_v1* out) {
    if (!s) return -1;
    return static_cast<const pineforge::BacktestEngine*>(s)->report_sink_summary_v1(out);
}

} // extern "C"

extern "C" {

PF_API int strategy_set_report_sink_fd_v1(pf_strategy_t s, const pf_report_sink_fd_v1* sink) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)->set_report_sink_fd_v1(sink);
    });
}

} // extern "C"

extern "C" {

PF_API int strategy_set_scratch_tables_v1(pf_strategy_t s, const pf_scratch_tables_v1* config) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)->set_scratch_tables_v1(config);
    });
}

PF_API int strategy_set_cache_policy_v1(pf_strategy_t s, const pf_cache_policy_v1* policy) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)->set_cache_policy_v1(policy);
    });
}

PF_API int strategy_set_scratch_io_policy_v1(pf_strategy_t s, const pf_scratch_io_policy_v1* policy) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)->set_scratch_io_policy_v1(policy);
    });
}

PF_API uint32_t strategy_stream_engine_layout_version(void) {
    static_assert(PF_STREAM_ENGINE_LAYOUT_VERSION >= 7u,
                  "this consumer needs the layout that carries limit_fill_penetration_ticks");
    return PF_STREAM_ENGINE_LAYOUT_VERSION;
}

} // extern "C"

extern "C" {
PF_API int pf_output_series_limit_set_checked(
        const int64_t* maximum, char* error, size_t error_capacity) {
    return pineforge::BacktestEngine::set_output_series_limit_checked(
        maximum, error, error_capacity);
}

PF_API int pf_output_series_limit_failure(int64_t* maximum) {
    return pineforge::BacktestEngine::output_series_limit_failure(maximum);
}

PF_API int pf_map_pairs_limit_set_checked(
        const int64_t* maximum, char* error, size_t error_capacity) {
    return pineforge::detail::set_list_limit_checked(
        &pineforge::detail::ListLimits::map, "max map pairs must not be negative",
        maximum, error, error_capacity);
}

PF_API int pf_array_elements_limit_set_checked(
        const int64_t* maximum, char* error, size_t error_capacity) {
    return pineforge::detail::set_list_limit_checked(
        &pineforge::detail::ListLimits::array, "max array elements must not be negative",
        maximum, error, error_capacity);
}

PF_API int pf_matrix_elements_limit_set_checked(
        const int64_t* maximum, char* error, size_t error_capacity) {
    return pineforge::detail::set_list_limit_checked(
        &pineforge::detail::ListLimits::matrix, "max matrix elements must not be negative",
        maximum, error, error_capacity);
}

/* The host's scalar account-currency rate (pineforge.h): 0 when a finite
 * positive rate was installed, -1 for a NULL handle, an invalid rate (which
 * restores the 1.0 ledger fallback and clears the supplied mark) or a call the
 * engine refuses once a stream's warmup has begun. */
PF_API int strategy_set_account_currency_fx_scalar(pf_strategy_t s, double rate) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)
                       ->set_account_currency_fx_scalar(rate)
            ? 0 : -1;
    });
}

PF_API int strategy_set_currency_rate_series(
        pf_strategy_t s, const char* from, const char* to, const int64_t* times,
        const double* rates, int64_t count) {
    return pf_cabi_int(s, [&] {
        if (!s || !from || !to) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)
                       ->set_currency_rate_series(from, to, times, rates, count)
            ? 0 : -1;
    });
}

PF_API int strategy_release_run_results_v1(pf_strategy_t s) {
    if (!s) return -1;
    auto& engine = *static_cast<pineforge::BacktestEngine*>(s);
    return pf_cabi_int(s, [&] {
        try {
            if (pineforge::native_c_host_in_postrun_hook_frame(&engine))
                throw pineforge::detail::ActiveRunResultsRelease();
            engine.release_run_results();
            return 0;
        } catch (const pineforge::detail::ActiveRunResultsRelease&) {
            pineforge::NativeExecutionConsumer::note_cabi_run_results_release_refusal(engine);
            return -1;
        }
    });
}

PF_API int strategy_set_scratch_live_order_ids_limit_v1(pf_strategy_t s, uint64_t limit) {
    return pf_cabi_int(s, [&] {
        if (!s) return -1;
        return static_cast<pineforge::BacktestEngine*>(s)->set_scratch_live_order_ids_limit(limit);
    });
}
} // extern "C"

namespace pineforge::detail {
void note_cabi_run_results_read_refusal(BacktestEngine& engine,
                                       const std::exception& error) noexcept {
    note_cabi_refusal(&engine, &error);
}
} // namespace pineforge::detail

#include <pineforge/checked_settings.hpp>
#include <pineforge/detail/ta_lookback.hpp>

extern "C" {
PF_API int pf_ta_lookback_limit_set_checked(
        const int64_t* maximum, char* error, size_t error_capacity) {
    return pineforge::checked_settings::boundary(error, error_capacity, [&] {
        pineforge::checked_settings::require(!maximum || *maximum >= 0,
                                             "TA lookback limit must not be negative");
        pineforge::detail::exchange_ta_lookback_limit(maximum ? *maximum : 0);
    });
}
} // extern "C"

// The bytes a run needs, read before it. memory_plan.cpp owns every check.
#include <pineforge/memory_plan.h>

namespace pineforge { inline namespace engine_script_run_v23 {
int native_memory_plan_v1(const BacktestEngine*, const pf_memory_plan_input_v1*,
                          pf_memory_plan_v1*) noexcept;
} }

extern "C" {
PF_API int strategy_memory_plan_v1(pf_strategy_t strategy, const pf_memory_plan_input_v1* input,
                                   pf_memory_plan_v1* plan) {
    return pineforge::native_memory_plan_v1(
        static_cast<pineforge::BacktestEngine*>(strategy), input, plan);
}
} // extern "C"

// Bars out of CSV text. bar_csv.cpp owns the reader.
#include "bar_csv.hpp"

extern "C" {
PF_API int pf_bar_csv_read_v1(pf_bar_csv_v1* piece) {
    if (!piece || piece->struct_size != sizeof *piece || piece->version != 1) return PF_BAR_CSV_INVALID;
    return pineforge::read_bar_csv(*piece);
}
} // extern "C"

// The rows of a report out of its file. report_sink_writer.cpp writes the lines and takes them apart.
#include "report_sink_writer.hpp"

extern "C" {
PF_API int pf_report_rows_take_v1(pf_report_rows_v1* piece) {
    if (!piece || piece->struct_size != sizeof *piece || piece->version != 1) return PF_REPORT_ROWS_INVALID;
    return pineforge::report_sink::take_rows(*piece);
}
} // extern "C"
