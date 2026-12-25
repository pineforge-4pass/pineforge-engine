#!/usr/bin/env python3
"""CI guardrail: runtime-side PF_API implementations stay documented.

Three inventories, pinned independently so neither can drift into another:

  1. The compiled-strategy surface. pineforge.h plus the v1 headers named in
     RUNTIME_HEADERS list the harness-facing symbols; only those in
     EXPECTED_RUNTIME are defined in the static runtime (src/c_abi.cpp) — the
     rest are emitted per-strategy by the transpiler. If that split changes,
     update EXPECTED_RUNTIME below and the comment block in c_abi.cpp together.

  2. The C-level native host API (R5 lane L13). Its declarations live in
     include/pineforge/native_c_api.h and its implementations in
     src/native_c_host.cpp, so they do not move the counts above; they are
     pinned by EXPECTED_NATIVE_C_API instead. Adding or removing a symbol
     there without updating that list fails this script's stage,
     source-guard-c-abi (ci_preflight and every ci_verify profile), exactly as
     it does for c_abi.cpp.

  3. The native module macro (native_module.hpp). Its ordinary entries implement
     generated-strategy declarations, while its one optional metrics-only
     capability belongs to the module and MUST NOT enter EXPECTED_RUNTIME.
     Pin both the macro's definitions and the optional declaration separately;
     the legacy header/runtime counts above do not include this optional group.
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

EXPECTED_RUNTIME = frozenset({
    "strategy_closed_trade_entry_incarnation",
    "strategy_set_trace_enabled",
    "strategy_set_trade_start_time",
    "strategy_set_chart_timezone",
    "strategy_set_syminfo_timezone",
    "strategy_set_syminfo_session",
    "strategy_set_syminfo_type",
    "strategy_set_syminfo_string",
    "strategy_add_syminfo_session_correction",
    "strategy_add_syminfo_session_holiday",
    "strategy_set_syminfo_mintick",
    "strategy_set_syminfo_tick_table",
    "strategy_set_syminfo_pointvalue",
    "strategy_set_syminfo_metadata",
    "strategy_set_account_currency_fx_series",
    "strategy_set_aux_security_feed",
    "strategy_set_aux_security_feed_borrowed_v1",
    "strategy_set_aux_security_finer_feed",
    "strategy_set_native_security_feed",
    "strategy_get_last_error",
    "strategy_stream_begin",
    "strategy_stream_api_version",
    "strategy_stream_push_bar",
    "strategy_stream_order_actions_len",
    "strategy_stream_order_action_get",
    "strategy_stream_order_actions_clear",
    "strategy_stream_state_hash",
    "strategy_stream_push_tick",
    "strategy_stream_push_calculation",
    "strategy_stream_push_ticks",
    "strategy_stream_advance_time",
    "strategy_stream_end",
    "strategy_stream_fill_report",
    "strategy_request_abort",
    "strategy_last_run_status",
    "strategy_set_realtime_tail",
    "strategy_set_probe_suppress_tail_logic",
    "strategy_set_path_order",
    "strategy_last_bar_dual_entry_path",
    "strategy_set_broker_state_hash_recording",
    "strategy_broker_state_hash",
    "strategy_state_query_status_v1",
    "strategy_pending_orders_len",
    "strategy_pending_order_get",
    "strategy_pending_order_layout",
    "strategy_pending_order_fill_qty",
    "strategy_pending_order_level_resolved",
    "strategy_pending_order_effective_levels",
    "strategy_trail_best_price",
    "strategy_position_avg_price",
    "strategy_position_cycle_seq",
    "strategy_closed_trade_entry_id",
    "strategy_closed_trade_entry_comment",
    "strategy_closed_trade_exit_id",
    "strategy_closed_trade_exit_comment",
    "strategy_closed_trade_close_cause",
    "strategy_release_run_results_v1",
    "strategy_position_size",
    "strategy_current_equity",
    "strategy_initial_capital",
    "strategy_net_profit_sum",
    "strategy_report_pointvalue",
    "strategy_set_report_replay_v1",
    "strategy_set_trade_totals_fd_v1",
    "strategy_script_bars_processed",
    "pf_version_get",
    "pf_version_string",
    "pf_abi_version",
    "strategy_execution_contract",
    "strategy_configure_native_v1",
    "strategy_configure_native_fx_curve_v1",
    "strategy_configure_native_fx_curve_ext_v1",
    "strategy_set_symbol_feed",
    "strategy_set_symbol_feed_borrowed_v1",
    "strategy_set_symbol_feed_column",
    "strategy_set_symbol_facts",
    "strategy_set_recorded_series",
    "strategy_set_chart_bars",
    "strategy_get_last_error_code",
    "strategy_get_last_error_args",
    "strategy_get_run_warnings",
    "strategy_write_run_warnings_v1",
    # Recorded outputs (group pf_outputs): the switch and the readers. The
    # group's three per-library declarations (strategy_outputs_api_version,
    # strategy_outputs_manifest, strategy_signal_safety_receipt) are generated
    # per module, so they count as declarations only.
    "strategy_outputs_set_enabled",
    "strategy_outputs_series_count",
    "strategy_outputs_bars_len",
    "strategy_outputs_bar_times_copy",
    "strategy_outputs_series_copy",
    "strategy_outputs_events_len",
    "strategy_outputs_event_get",
    "strategy_outputs_events_clear",
    "strategy_outputs_constants_copy",
    # Execution observer v1 (execution_observer.h) and selected window v1
    # (selected_window.h): each header's version getter, setter and reader.
    "pf_execution_observer_version",
    "strategy_set_execution_observer_v1",
    "strategy_execution_observation_v1",
    "pf_selected_window_version",
    "strategy_set_selected_window_v1",
    "strategy_selected_window_counts_v1",
    "pf_report_sink_version",
    "pf_report_scratch_arena_stats",
    "pf_report_cache_stats",
    "strategy_require_report_scratch_arena_v1",
    "strategy_report_sink_diagnostics_v1",
    "pf_run_abort_install_sigterm_v1",
    "pf_run_abort_requested_v1",
    "pf_run_abort_restore_sigterm_v1",
    "strategy_set_report_sink_v1",
    "strategy_set_report_sink_fd_v1",
    "strategy_report_sink_receipt_v1",
    "strategy_set_scratch_tables_v1",
    "strategy_set_scratch_live_order_ids_limit_v1",
    "strategy_set_cache_policy_v1",
    "strategy_set_scratch_io_policy_v1",
    "strategy_report_sink_summary_v1",
    "strategy_stream_engine_layout_version", "pf_output_series_limit_set_checked", "pf_output_series_limit_failure",
    "pf_map_pairs_limit_set_checked", "strategy_memory_plan_v1", "pf_bar_csv_read_v1", "pf_report_rows_take_v1",
    "pf_heap_files_v1", "pf_heap_files_own_limit_v1",
    "pf_array_elements_limit_set_checked", "pf_matrix_elements_limit_set_checked",
    "pf_ta_lookback_limit_set_checked",
    # The host's scalar account-currency rate, beside the curve setter above.
    "strategy_set_account_currency_fx_scalar",
    # The rates of one pair of currencies.
    "strategy_set_currency_rate_series",
})

# The headers under include/pineforge/ whose PF_API declarations are read as one
# set for the two counts below: pineforge.h plus the five additive v1 headers,
# every symbol of which is defined in src/c_abi.cpp. native_c_api.h is not one
# of them: it is the independent inventory pinned by EXPECTED_NATIVE_C_API.
RUNTIME_HEADERS = (
    "pineforge.h",
    "execution_observer.h",
    "selected_window.h",
    "report_sink.h", "memory_plan.h", "bar_csv.h",
)

# Source inventory: pineforge.h 131 + observer 3 + window 3 + sink 6 + memory plan 3 + bars from CSV 1.
# strategy_set_account_currency_fx_scalar brought the counts to 126/106.
# strategy_release_run_results_v1 brought the counts to 127/107.
# expectation corrected: 127 -> 128 and 107 -> 108, because pineforge.h declares
# and c_abi.cpp implements strategy_set_scratch_live_order_ids_limit_v1.
# expectation corrected: 128 -> 129 and 108 -> 109, because the C ABI adds
# pf_ta_lookback_limit_set_checked.
# expectation corrected: 129 -> 130 and 109 -> 110, because pineforge.h
# declares and c_abi.cpp implements strategy_set_syminfo_tick_table (#1189).
# expectation corrected: 130 -> 131 and 110 -> 111, because pineforge.h
# declares and c_abi.cpp implements strategy_closed_trade_entry_comment (#1207).
# expectation corrected: 131 -> 132 and 111 -> 112, because pineforge.h
# declares and c_abi.cpp implements strategy_set_aux_security_finer_feed (#1339).
# The trade totals setter, the live calculation, session corrections and
# holidays each add one declaration and one definition.
# expectation corrected: 136 -> 137 and 116 -> 117, because memory_plan.h
# declares and c_abi.cpp implements strategy_memory_plan_v1.
# expectation corrected: 137 -> 138 and 117 -> 118, because pineforge.h
# declares and c_abi.cpp implements strategy_write_run_warnings_v1.
# expectation corrected: 138 -> 140 and 118 -> 120, because pineforge.h declares
# and c_abi.cpp implements pf_array_elements_limit_set_checked and
# pf_matrix_elements_limit_set_checked.
# expectation corrected: 140 -> 141 and 120 -> 121, because pineforge.h
# declares and c_abi.cpp implements strategy_set_aux_security_feed_borrowed_v1.
# expectation corrected: 141 -> 142 and 121 -> 122, because bar_csv.h
# declares and c_abi.cpp implements pf_bar_csv_read_v1.
# expectation corrected: 142 -> 143 and 122 -> 123, because report_sink.h
# declares and c_abi.cpp implements pf_report_rows_take_v1.
# expectation corrected: 143 -> 144 and 123 -> 124, because pineforge.h
# declares and c_abi.cpp implements strategy_set_currency_rate_series.
# expectation corrected: 144 -> 145 and 124 -> 125, because pineforge.h
# declares and c_abi.cpp implements strategy_set_chart_bars.
# expectation corrected: 145 -> 147 and 125 -> 127, because memory_plan.h declares
# and c_abi.cpp implements pf_heap_files_v1 and pf_heap_files_own_limit_v1.
EXPECTED_PUBLIC_DECLARATIONS = 147
# Twenty declarations remain generated.
EXPECTED_RUNTIME_IMPLEMENTATIONS = 127

# Per-module implementations, never static-runtime implementations. The
# capability has its own declaration in native_module.hpp; the other eight
# declarations belong to pineforge.h and its generated-strategy surface.
EXPECTED_NATIVE_MODULE = frozenset({
    "strategy_create",
    "strategy_free",
    "strategy_set_input",
    "strategy_set_override",
    "strategy_set_magnifier_volume_weighted",
    "run_backtest",
    "run_backtest_full",
    "report_free",
    "strategy_metrics_only_capability_v1",
})
EXPECTED_OPTIONAL_MODULE = frozenset({
    "strategy_metrics_only_capability_v1",
})
EXPECTED_NATIVE_MODULE_IMPLEMENTATIONS = 9
EXPECTED_OPTIONAL_MODULE_DECLARATIONS = 1

# Runtime setters whose data a stream cannot take: the source host refuses
# stream_begin() while any of them holds data (the exchange's own bars, the five
# symbol-data setters, the chart's own bars and the feed beside them). Each declaration's own doc comment in pineforge.h must say so, so
# the contract cannot drop out of the header while the refusal stays in the host
# (or the other way round unnoticed): the phrase is pinned below.
HISTORICAL_ONLY_RUNTIME = frozenset({
    "strategy_set_aux_security_feed",
    "strategy_set_aux_security_feed_borrowed_v1",
    "strategy_set_native_security_feed",
    "strategy_set_symbol_feed",
    "strategy_set_symbol_feed_borrowed_v1",
    "strategy_set_symbol_feed_column",
    "strategy_set_symbol_facts",
    "strategy_set_recorded_series",
    "strategy_set_chart_bars",
})
HISTORICAL_ONLY_PHRASE = "stream_begin() fails closed"

# The C-level native host API. Additive to the runtime above: every symbol here is
# declared in include/pineforge/native_c_api.h and implemented in
# src/native_c_host.cpp, and neither file contributes to the two counts above.
EXPECTED_NATIVE_C_API = frozenset({
    "strategy_native_api_version",
    "strategy_native_host_create_v1",
    "strategy_native_host_free",
    "strategy_native_run_v1",
    "strategy_native_report_free_v1",
    "strategy_native_submit_v1",
    "strategy_native_replace_v1",
    "strategy_native_replace_ext_v1",
    "strategy_native_reprice_v1",
    "strategy_native_cancel_v1",
    "strategy_native_cancel_all_v1",
    "strategy_native_cancel_where_v1",
    "strategy_native_execute_current_v1",
    "strategy_native_position_v1",
    "strategy_native_working_len_v1",
    "strategy_native_working_get_v1",
    "strategy_native_open_lot_count_v1",
    "strategy_native_open_lot_get_v1",
    "strategy_native_events_v1",
    "strategy_native_state_v1",
    "strategy_native_declare_subscriptions_v1",
    "strategy_native_partial_bar_v1",
    "strategy_native_recalculations_v1",
    "strategy_native_trail_state_v1",
    "strategy_native_series_bar_v1",
    "strategy_native_marked_equity_v1",
    "strategy_native_liquidation_price_v1",
    "strategy_native_risk_state_v1",
    "strategy_native_margin_call_v1",
    "strategy_native_continuation_hash_v1",
    "strategy_native_cohort_open_v1",
    "strategy_native_cohort_add_v1",
    "strategy_native_cohort_remove_v1",
    "strategy_configure_native_ext_v1",
    "strategy_configure_native_ext_result_v1",
    "strategy_native_append_auxiliary_bars_v1",
    "strategy_native_declare_opened_lot_entry_bar_mask_v1",
    "strategy_native_declare_subscriptions_ext_v1",
    "strategy_native_declare_auxiliary_feed_v1",
    "strategy_native_append_auxiliary_bars_ext_v1",
    "strategy_native_sized_units_v1",
    "strategy_native_acknowledge_events_v1",
    "strategy_native_mark_report_point_v1",
    "strategy_native_event_window_v1",
    "strategy_native_events_dropped_v1",
    "strategy_native_timeframe_bar_interval_v1",
})

EXPECTED_NATIVE_C_API_DECLARATIONS = 46
EXPECTED_NATIVE_C_API_IMPLEMENTATIONS = 46

_PF_API_DECL = re.compile(r"^\s*PF_API\b.+\b(\w+)\s*\(")
_EXTERN_PF_API_DECL = re.compile(r'^\s*extern\s+"C"\s+PF_API\b.+\b(\w+)\s*\(')


def _pf_api_names(path: Path) -> list[str]:
    out: list[str] = []
    for line in path.read_text(encoding="utf-8").splitlines():
        m = _PF_API_DECL.match(line)
        if m:
            out.append(m.group(1))
    return out


def main() -> int:
    include_dir = ROOT / "include" / "pineforge"
    header = include_dir / "pineforge.h"
    headers = [include_dir / name for name in RUNTIME_HEADERS]
    declared_in = ", ".join(RUNTIME_HEADERS)
    c_abi = ROOT / "src" / "c_abi.cpp"
    if not all(path.is_file() for path in headers) or not c_abi.is_file():
        print(f"check_c_abi_runtime: missing {declared_in} or c_abi.cpp", file=sys.stderr)
        return 2

    header_funcs = [name for path in headers for name in _pf_api_names(path)]
    c_abi_funcs = _pf_api_names(c_abi)

    hdr_set = set(header_funcs)
    abi_set = set(c_abi_funcs)

    if len(EXPECTED_RUNTIME) != EXPECTED_RUNTIME_IMPLEMENTATIONS:
        print(
            "check_c_abi_runtime: EXPECTED_RUNTIME count "
            f"{len(EXPECTED_RUNTIME)} != {EXPECTED_RUNTIME_IMPLEMENTATIONS}",
            file=sys.stderr,
        )
        return 1

    if len(header_funcs) != len(hdr_set):
        print(f"check_c_abi_runtime: duplicate PF_API lines across {declared_in}",
              file=sys.stderr)
        return 1

    if len(c_abi_funcs) != len(abi_set):
        print("check_c_abi_runtime: duplicate PF_API lines in c_abi.cpp", file=sys.stderr)
        return 1

    if len(header_funcs) != EXPECTED_PUBLIC_DECLARATIONS:
        print(
            f"check_c_abi_runtime: {declared_in} PF_API declaration count "
            f"{len(header_funcs)} != {EXPECTED_PUBLIC_DECLARATIONS}",
            file=sys.stderr,
        )
        return 1

    if len(c_abi_funcs) != EXPECTED_RUNTIME_IMPLEMENTATIONS:
        print(
            "check_c_abi_runtime: c_abi.cpp runtime implementation count "
            f"{len(c_abi_funcs)} != {EXPECTED_RUNTIME_IMPLEMENTATIONS}",
            file=sys.stderr,
        )
        return 1

    if abi_set != EXPECTED_RUNTIME:
        print(
            f"check_c_abi_runtime: c_abi.cpp PF_API set {sorted(abi_set)} "
            f"!= expected {sorted(EXPECTED_RUNTIME)}",
            file=sys.stderr,
        )
        return 1

    if not abi_set <= hdr_set:
        print(
            "check_c_abi_runtime: c_abi.cpp implements PF_API symbols "
            f"not declared in {declared_in}: {sorted(abi_set - hdr_set)}",
            file=sys.stderr,
        )
        return 1

    missing = _historical_only_undocumented(header.read_text(encoding="utf-8"))
    if missing:
        print(
            "check_c_abi_runtime: pineforge.h no longer says a stream refuses the data of "
            f"{missing} (each declaration's own doc comment must carry "
            f"{HISTORICAL_ONLY_PHRASE!r})",
            file=sys.stderr,
        )
        return 1

    result = _check_native_c_api(hdr_set, abi_set)
    if result:
        return result
    return _check_native_module(hdr_set, abi_set)


def _check_native_module(hdr_set: set[str], abi_set: set[str]) -> int:
    """Keep optional module capability separate from the static runtime."""
    header = ROOT / "include" / "pineforge" / "native_module.hpp"
    if not header.is_file():
        print("check_c_abi_runtime: missing native_module.hpp", file=sys.stderr)
        return 2
    definitions = _pf_api_names(header)
    declarations = [
        match.group(1)
        for line in header.read_text(encoding="utf-8").splitlines()
        if (match := _EXTERN_PF_API_DECL.match(line))
    ]
    if (len(EXPECTED_NATIVE_MODULE) != EXPECTED_NATIVE_MODULE_IMPLEMENTATIONS
            or len(EXPECTED_OPTIONAL_MODULE) != EXPECTED_OPTIONAL_MODULE_DECLARATIONS):
        print("check_c_abi_runtime: inconsistent native-module inventory counts",
              file=sys.stderr)
        return 1
    if (len(definitions) != EXPECTED_NATIVE_MODULE_IMPLEMENTATIONS
            or set(definitions) != EXPECTED_NATIVE_MODULE):
        print(
            f"check_c_abi_runtime: native_module.hpp macro PF_API set {sorted(definitions)} "
            f"!= expected {sorted(EXPECTED_NATIVE_MODULE)}",
            file=sys.stderr,
        )
        return 1
    if (len(declarations) != EXPECTED_OPTIONAL_MODULE_DECLARATIONS
            or set(declarations) != EXPECTED_OPTIONAL_MODULE):
        print(
            f"check_c_abi_runtime: native_module.hpp optional PF_API declarations "
            f"{sorted(declarations)} != expected {sorted(EXPECTED_OPTIONAL_MODULE)}",
            file=sys.stderr,
        )
        return 1
    if EXPECTED_OPTIONAL_MODULE & (hdr_set | abi_set | EXPECTED_NATIVE_C_API):
        print("check_c_abi_runtime: optional module export entered a runtime inventory",
              file=sys.stderr)
        return 1
    ordinary = EXPECTED_NATIVE_MODULE - EXPECTED_OPTIONAL_MODULE
    if not ordinary <= hdr_set - abi_set:
        print("check_c_abi_runtime: native module entries must implement generated declarations",
              file=sys.stderr)
        return 1
    return 0


def _historical_only_undocumented(header_text: str) -> list[str]:
    """The HISTORICAL_ONLY_RUNTIME setters whose declaration is not preceded,
    since the previous PF_API declaration, by the stream-refusal phrase."""
    missing: list[str] = []
    lines = header_text.splitlines()
    declarations = [(i, m.group(1)) for i, line in enumerate(lines)
                    if (m := _PF_API_DECL.match(line))]
    for k, (line_no, name) in enumerate(declarations):
        if name not in HISTORICAL_ONLY_RUNTIME:
            continue
        start = declarations[k - 1][0] + 1 if k > 0 else 0
        doc = " ".join(part.strip(" */") for part in lines[start:line_no])
        if HISTORICAL_ONLY_PHRASE not in " ".join(doc.split()):
            missing.append(name)
    found = {name for _, name in declarations}
    missing.extend(sorted(HISTORICAL_ONLY_RUNTIME - found))
    return missing


def _check_native_c_api(hdr_set: set[str], abi_set: set[str]) -> int:
    """Pin the L13 C-level native host API, the second runtime inventory."""
    header = ROOT / "include" / "pineforge" / "native_c_api.h"
    impl = ROOT / "src" / "native_c_host.cpp"
    if not header.is_file() or not impl.is_file():
        print("check_c_abi_runtime: missing native_c_api.h or native_c_host.cpp",
              file=sys.stderr)
        return 2

    if len(EXPECTED_NATIVE_C_API) != EXPECTED_NATIVE_C_API_DECLARATIONS:
        print(
            "check_c_abi_runtime: EXPECTED_NATIVE_C_API count "
            f"{len(EXPECTED_NATIVE_C_API)} != {EXPECTED_NATIVE_C_API_DECLARATIONS}",
            file=sys.stderr,
        )
        return 1

    if EXPECTED_NATIVE_C_API_DECLARATIONS != EXPECTED_NATIVE_C_API_IMPLEMENTATIONS:
        print(
            "check_c_abi_runtime: every native C API declaration must be "
            "implemented in the runtime",
            file=sys.stderr,
        )
        return 1

    header_funcs = _pf_api_names(header)
    impl_funcs = _pf_api_names(impl)
    header_names = set(header_funcs)
    impl_names = set(impl_funcs)

    if len(header_funcs) != len(header_names):
        print("check_c_abi_runtime: duplicate PF_API lines in native_c_api.h", file=sys.stderr)
        return 1

    if len(impl_funcs) != len(impl_names):
        print("check_c_abi_runtime: duplicate PF_API lines in native_c_host.cpp",
              file=sys.stderr)
        return 1

    if header_names != EXPECTED_NATIVE_C_API:
        print(
            f"check_c_abi_runtime: native_c_api.h PF_API set {sorted(header_names)} "
            f"!= expected {sorted(EXPECTED_NATIVE_C_API)}",
            file=sys.stderr,
        )
        return 1

    if impl_names != EXPECTED_NATIVE_C_API:
        print(
            f"check_c_abi_runtime: native_c_host.cpp PF_API set {sorted(impl_names)} "
            f"!= expected {sorted(EXPECTED_NATIVE_C_API)}",
            file=sys.stderr,
        )
        return 1

    # The two inventories are disjoint by construction: the native C API is
    # additive, so it may never redefine or shadow a compiled-strategy symbol.
    overlap = EXPECTED_NATIVE_C_API & (hdr_set | abi_set)
    if overlap:
        print(
            "check_c_abi_runtime: native C API symbols also appear in the "
            f"compiled-strategy surface: {sorted(overlap)}",
            file=sys.stderr,
        )
        return 1

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
