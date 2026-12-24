#!/usr/bin/env python3
import ctypes
import csv
import itertools
import sys
from pathlib import Path

# Share the host's descriptor and policy arithmetic, including typed refusals.
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "docker"))
from run_json import (RunFailure, _bind_cache_policy, _bind_scratch_tables, _check_bench_run,
                      apply_scratch_tables, default_scratch_manifest, failure_line)

class pf_bar_t(ctypes.Structure):
    _fields_ = [
        ("open", ctypes.c_double),
        ("high", ctypes.c_double),
        ("low", ctypes.c_double),
        ("close", ctypes.c_double),
        ("volume", ctypes.c_double),
        ("timestamp", ctypes.c_int64),
    ]

class pf_trade_t(ctypes.Structure):
    _fields_ = [
        ("entry_time", ctypes.c_int64),
        ("exit_time", ctypes.c_int64),
        ("entry_price", ctypes.c_double),
        ("exit_price", ctypes.c_double),
        ("pnl", ctypes.c_double),
        ("pnl_pct", ctypes.c_double),
        ("is_long", ctypes.c_int),
        ("max_runup", ctypes.c_double),
        ("max_drawdown", ctypes.c_double),
        ("qty", ctypes.c_double),
        ("commission", ctypes.c_double),
        ("entry_bar_index", ctypes.c_int32),
        ("exit_bar_index", ctypes.c_int32),
        ("open_at_end", ctypes.c_int32),   # ABI v3: range-end close row
        ("entry_commission", ctypes.c_double),  # ABI v9: the paid entry share of the commission
    ]

class pf_trade_stats_t(ctypes.Structure):
    _fields_ = [
        ("num_trades", ctypes.c_int32), ("num_wins", ctypes.c_int32),
        ("num_losses", ctypes.c_int32), ("num_even", ctypes.c_int32),
        ("percent_profitable", ctypes.c_double),
        ("net_profit", ctypes.c_double), ("net_profit_pct", ctypes.c_double),
        ("gross_profit", ctypes.c_double), ("gross_profit_pct", ctypes.c_double),
        ("gross_loss", ctypes.c_double), ("gross_loss_pct", ctypes.c_double),
        ("profit_factor", ctypes.c_double),
        ("avg_trade", ctypes.c_double), ("avg_trade_pct", ctypes.c_double),
        ("avg_win", ctypes.c_double), ("avg_win_pct", ctypes.c_double),
        ("avg_loss", ctypes.c_double), ("avg_loss_pct", ctypes.c_double),
        ("ratio_avg_win_avg_loss", ctypes.c_double),
        ("largest_win", ctypes.c_double), ("largest_win_pct", ctypes.c_double),
        ("largest_loss", ctypes.c_double), ("largest_loss_pct", ctypes.c_double),
        ("commission_paid", ctypes.c_double),
        ("expectancy", ctypes.c_double),
        ("max_consecutive_wins", ctypes.c_int32), ("max_consecutive_losses", ctypes.c_int32),
        ("avg_bars_in_trade", ctypes.c_double), ("avg_bars_in_wins", ctypes.c_double),
        ("avg_bars_in_losses", ctypes.c_double),
    ]

class pf_equity_stats_t(ctypes.Structure):
    _fields_ = [
        ("max_equity_drawdown", ctypes.c_double), ("max_equity_drawdown_pct", ctypes.c_double),
        ("max_equity_runup", ctypes.c_double), ("max_equity_runup_pct", ctypes.c_double),
        ("buy_hold_return", ctypes.c_double), ("buy_hold_return_pct", ctypes.c_double),
        # The C field names. The JSON report keys of these two stay
        # sharpe_tv / sortino_tv (ADR-0001, "Deprecated public spellings").
        ("sharpe_monthly", ctypes.c_double), ("sortino_monthly", ctypes.c_double),
        ("sharpe_bar", ctypes.c_double), ("sortino_bar", ctypes.c_double),
        ("cagr", ctypes.c_double), ("calmar", ctypes.c_double),
        ("recovery_factor", ctypes.c_double), ("time_in_market_pct", ctypes.c_double),
        ("open_pl", ctypes.c_double),
    ]

class pf_metrics_t(ctypes.Structure):
    _fields_ = [("all", pf_trade_stats_t), ("longs", pf_trade_stats_t),
                ("shorts", pf_trade_stats_t), ("equity", pf_equity_stats_t)]

class pf_equity_point_t(ctypes.Structure):
    _fields_ = [("time_ms", ctypes.c_int64), ("equity", ctypes.c_double),
                ("open_profit", ctypes.c_double)]

class pf_security_diag_t(ctypes.Structure):
    _fields_ = [
        ("sec_id", ctypes.c_int),
        ("feed_count", ctypes.c_int64),
        ("complete_count", ctypes.c_int64),
        ("partial_count", ctypes.c_int64),
    ]

class pf_trace_entry_t(ctypes.Structure):
    _fields_ = [
        ("timestamp", ctypes.c_int64),
        ("bar_index", ctypes.c_int32),
        ("name_id", ctypes.c_int32),
        ("value", ctypes.c_double),
    ]

class pf_report_t(ctypes.Structure):
    _fields_ = [
        ("total_trades", ctypes.c_int),
        ("trades", ctypes.POINTER(pf_trade_t)),
        ("trades_len", ctypes.c_int),
        ("net_profit", ctypes.c_double),

        ("input_bars_processed", ctypes.c_int64),
        ("script_bars_processed", ctypes.c_int64),

        ("security_feeds_total", ctypes.c_int64),
        ("security_complete_total", ctypes.c_int64),
        ("security_partial_total", ctypes.c_int64),

        ("magnifier_sub_bars_total", ctypes.c_int64),
        ("magnifier_sample_ticks_total", ctypes.c_int64),

        ("input_tf_seconds", ctypes.c_int),
        ("script_tf_seconds", ctypes.c_int),
        ("script_tf_ratio", ctypes.c_int),
        ("needs_aggregation", ctypes.c_int),
        ("bar_magnifier_enabled", ctypes.c_int),

        ("security_diag", ctypes.POINTER(pf_security_diag_t)),
        ("security_diag_len", ctypes.c_int),

        ("trace", ctypes.POINTER(pf_trace_entry_t)),
        ("trace_len", ctypes.c_int),
        ("trace_names", ctypes.POINTER(ctypes.c_char_p)),
        ("trace_names_len", ctypes.c_int),

        ("metrics", pf_metrics_t),
        ("equity_curve", ctypes.POINTER(pf_equity_point_t)),
        ("equity_curve_len", ctypes.c_int64),  # int64, NOT c_int
        ("broker_state_hash", ctypes.POINTER(ctypes.c_uint64)),
        ("broker_state_hash_len", ctypes.c_int64),
    ]

# pf_report_t is caller-allocated; a layout mismatch means the runtime
# writes past this script's report buffer. Verify the ABI before running.
# v4 added the live accessors and broker_state_hash after equity_curve_len.
# The mirrors already carry those fields; v5 requires rebuilt 1.8.0 modules
# without growing the C report/trade layouts; neither does v6's native run spec field.
# expectation corrected: 6 -> 7, because the public source adapter's
# placement struct gains the exit's requested percentage.
EXPECTED_PF_ABI = 10  # The native run spec includes symbol metadata.

def check_abi(lib):
    try:
        lib.pf_abi_version.restype = ctypes.c_int
        abi = lib.pf_abi_version()
    except AttributeError:
        raise RuntimeError(
            "strategy library predates pf_abi_version (ABI v1); rebuild it "
            "against the current pineforge runtime (pf_report_t grew).")
    if abi != EXPECTED_PF_ABI:
        raise RuntimeError(
            f"pineforge ABI mismatch: library reports {abi}, harness expects "
            f"{EXPECTED_PF_ABI}; rebuild.")

# The swept bench slot: the public analogue of the retired 19-scalping-wunder-bots
# (an EMA-cross scalper with tick-denominated take-profit / stop-loss exits).
SLUG = "021-composite-scalping-integration-01"

def main():
    repo_root = Path(__file__).parent.parent.parent.resolve()
    dylib_path = repo_root / "benchmarks/assets/strategies" / SLUG / "strategy.dylib"
    csv_path = repo_root / "benchmarks/assets/data/ETHUSDT_15.csv"

    if not dylib_path.exists():
        # Fallback to shared library extension suffix on Linux
        dylib_path = dylib_path.with_suffix(".so")

    if not dylib_path.exists():
        print(f"Error: Compiled strategy library not found at: {dylib_path}")
        print("Please compile the strategies first using: cmake --build build --target bench_strategies")
        return

    if not csv_path.exists():
        print(f"Error: OHLCV CSV file not found at: {csv_path}")
        return

    # Load shared library
    lib = ctypes.CDLL(str(dylib_path))
    check_abi(lib)

    # Declare functions
    lib.strategy_create.argtypes = [ctypes.c_char_p]
    lib.strategy_create.restype = ctypes.c_void_p

    lib.strategy_free.argtypes = [ctypes.c_void_p]
    lib.strategy_free.restype = None

    lib.strategy_set_input.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p]
    lib.strategy_set_input.restype = None

    lib.run_backtest.argtypes = [ctypes.c_void_p, ctypes.POINTER(pf_bar_t), ctypes.c_int, ctypes.POINTER(pf_report_t)]
    lib.run_backtest.restype = None

    lib.report_free.argtypes = [ctypes.POINTER(pf_report_t)]
    lib.report_free.restype = None

    _bind_scratch_tables(lib)
    _bind_cache_policy(lib)
    for name in ("strategy_get_last_error", "strategy_get_last_error_code",
                 "strategy_get_last_error_args"):
        if hasattr(lib, name):
            getattr(lib, name).argtypes = [ctypes.c_void_p]
            getattr(lib, name).restype = ctypes.c_char_p
    if hasattr(lib, "strategy_last_run_status"):
        lib.strategy_last_run_status.argtypes = [ctypes.c_void_p]
        lib.strategy_last_run_status.restype = ctypes.c_int

    # Load CSV
    bars_list = []
    print(f"Loading CSV data from {csv_path.name}...")
    with open(csv_path, "r") as f:
        reader = csv.reader(f)
        next(reader)  # Skip header: timestamp,open,high,low,close,volume
        for row in reader:
            if len(row) >= 6:
                b = pf_bar_t()
                b.timestamp = int(row[0])
                b.open = float(row[1])
                b.high = float(row[2])
                b.low = float(row[3])
                b.close = float(row[4])
                b.volume = float(row[5])
                bars_list.append(b)

    n = len(bars_list)
    bars_array = (pf_bar_t * n)(*bars_list)
    print(f"Loaded {n} bars successfully.")

    # Grid Search Parameters (around the script's defaults 5 / 13 / 15; the
    # "Stop loss (ticks)" input keeps its default of 7)
    fast_ema_range = [3, 5, 7]
    slow_ema_range = [11, 13, 15]
    take_profit_range = [10, 15, 20]

    best_profit = -float("inf")
    best_params = None

    print(f"Starting parameter sweep on {SLUG} strategy across {len(fast_ema_range)*len(slow_ema_range)*len(take_profit_range)} combinations...")

    for fast, slow, tp in itertools.product(fast_ema_range, slow_ema_range, take_profit_range):
        s = lib.strategy_create(None)
        if not s:
            print("Failed to create strategy instance!")
            continue

        report = pf_report_t()
        try:
            lib.strategy_set_input(s, b"Fast EMA", str(fast).encode())
            lib.strategy_set_input(s, b"Slow EMA", str(slow).encode())
            lib.strategy_set_input(s, b"Take profit (ticks)", str(tp).encode())

            # P0 policy for THIS trial, after its overrides/feed selection.
            # A fresh handle/run receives fresh occupancy, never its predecessor's.
            manifest = default_scratch_manifest(n)
            apply_scratch_tables(lib, s, manifest)
            lib.run_backtest(s, bars_array, n, ctypes.byref(report))
            _check_bench_run(lib, s)  # a failed trial cannot enter the ranking

            profit = report.net_profit
            trades = report.total_trades

            print(f"Params: Fast_EMA={fast}, Slow_EMA={slow}, TP_ticks={tp} | Net Profit = {profit:.2f} | Trades = {trades}")

            if profit > best_profit:
                best_profit = profit
                best_params = (fast, slow, tp)
        finally:
            try:
                lib.report_free(ctypes.byref(report))
            finally:
                lib.strategy_free(s)

    print("\n=== OPTIMIZATION COMPLETE ===")
    print(f"Best Profit: {best_profit:.2f}")
    print(f"Best Parameters: Fast EMA = {best_params[0]}, Slow EMA = {best_params[1]}, Take profit (ticks) = {best_params[2]}")

if __name__ == "__main__":
    try:
        main()
    except RunFailure as failure:
        sys.stderr.write(failure_line(str(failure), failure.code, failure.code_args))
        sys.exit(failure.exit_status)
