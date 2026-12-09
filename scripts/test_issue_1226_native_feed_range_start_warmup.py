"""Run the origin planner with an owned hourly-close script on a partial first hour."""
# Not measured on TradingView: invented bars; the expected values follow the rule stated in #1226.

import contextlib
import io
import sys
import unittest
from pathlib import Path
from unittest import mock

import run_strategy


MINUTE = 60_000
HOUR = 60 * MINUTE
MIDNIGHT = 19_000 * 24 * HOUR
ORIGIN = MIDNIGHT + 15 * MINUTE
CHART = [(MIDNIGHT + i * 15 * MINUTE, (4, 8, 3, 9)[i // 4]) for i in range(1, 16)]
HOURLY = [(MIDNIGHT + i * HOUR, close) for i, close in enumerate((4, 8, 3, 9))]


class FirstReversalTests(unittest.TestCase):
    def test_first_reversal_uses_the_declared_origin(self):
        # The script goes long on a rising requested close, short on a falling one.
        # From 00:15, the full hours close at 8, 3, 9: first short, then long.
        # Counting the partial hour adds 4 at the front: first long, then short.
        for route in ("chart", "native", "auxiliary"):
            with self.subTest(route=route):
                observations = []

                def run_script(chart_path, *, syminfo_metadata, native_security_feeds=None,
                               aux_security_ohlcv_csv=None, **kwargs):
                    origin = syminfo_metadata[run_strategy.SERIES_ORIGIN_KEY]
                    cutoff = syminfo_metadata.get(run_strategy.SECURITY_RANGE_START_KEY, origin)
                    if native_security_feeds:
                        periods = dict(HOURLY)
                    else:
                        periods = {}
                        source = CHART
                        if aux_security_ohlcv_csv:
                            source = [(ts + j * MINUTE, c) for ts, c in CHART for j in range(15)]
                        for stamp, close in source:
                            periods[stamp // HOUR * HOUR] = close
                    previous = side = reversal = None
                    for stamp, close in periods.items():
                        if stamp < cutoff:
                            continue
                        if previous is not None and close != previous:
                            rising = close > previous
                            if side is not None and rising != side:
                                reversal = (stamp + HOUR, rising)
                                break
                            side = rising
                        previous = close
                    observed_route = "native" if native_security_feeds else (
                        "auxiliary" if aux_security_ohlcv_csv else "chart")
                    observations.append((observed_route, cutoff, reversal))
                    return {"trades": [], "net_profit": 0, "input_bars_processed": len(CHART)}

                chart = Path("chart.csv")
                options = {"input_tf": "15", "script_tf": "15"}
                if route == "native":
                    options["native_security_feeds"] = {"60": {"path": Path("hour.csv")}}
                if route == "auxiliary":
                    options.update(aux_security_ohlcv_csv=Path("minute.csv"),
                                   aux_security_input_tf="1")
                script = mock.Mock(declares_bar_magnifier=False, run=run_script)
                # Keep inputs and output in memory; main still classifies the installed feeds
                # and passes the real plan to the script at the strategy-library boundary.
                with contextlib.ExitStack() as stack:
                    def patch(name, **kwargs):
                        stack.enter_context(mock.patch.object(run_strategy, name, **kwargs))

                    stack.enter_context(mock.patch.object(sys, "argv", [
                        "run_strategy.py", ".", "--ohlcv", str(chart)]))
                    stack.enter_context(mock.patch.object(Path, "exists", return_value=False))
                    stack.enter_context(mock.patch.dict(run_strategy.os.environ, {}, clear=True))
                    stack.enter_context(contextlib.redirect_stdout(io.StringIO()))
                    patch("_reads_derived_feed", return_value=False)
                    patch("inputs_run_kwargs", return_value=(chart, options))
                    patch("load_probe_requests", return_value=None)
                    patch("_load_tv_entry_span", return_value=(ORIGIN, CHART[-1][0]))
                    patch("_tv_first_bar", return_value=(ORIGIN, "chart start"))
                    patch("_feed_timestamps", return_value=[ts for ts, _ in CHART])
                    patch("_infer_bar_interval_ms", return_value=15 * MINUTE)
                    patch("_apply_range_end_regime", return_value="")
                    patch("find_strategy_lib", return_value=Path("strategy.so"))
                    patch("Strategy", return_value=script)
                    patch("write_engine_trades_csv")
                    result = run_strategy.main()
                print(route, "exit:", result, "expected:", 0)
                self.assertEqual(result, 0)
                expected = [(route, ORIGIN, (MIDNIGHT + 4 * HOUR, True))]
                print("route, origin and first reversal:", observations, "expected:", expected)
                self.assertEqual(observations, expected)


if __name__ == "__main__":
    unittest.main()
