#!/usr/bin/env python3
"""TradingView's first trade can come from an order placed several bars before
the bar it filled on; the run whose rows are written must keep that order.

run_strategy.py gates the engine's strategy commands (``trade_start_time``)
at the start of the window it derives from TradingView's trade list
(_tv_entry_emit_window): the loaded feed bar before the bar of TradingView's
first entry, i.e. the bar a first entry filled at the next bar's open was
placed on. The engine ignores a command issued on a bar earlier than that
start less one script interval (trading_window_active,
src/source/pine_strategy_commands.cpp). A limit or stop entry that rests for
several bars before it fills was placed earlier than that: the engine never
sees the placement, TradingView's first trade is missing from the rows, and
every later trade is the same.

The engine is stubbed by a fake that applies that gate rule to one synthetic
script: a limit entry placed on the bar where the script's own counter
starts, filled six bars later on TradingView's first entry bar, and a second
cycle placed well after any gate. The rows written must hold both of
TradingView's entries. Two shapes, each with a loaded feed that starts long
before the first order: no first computed bar on record, and a recorded first
computed bar between the feed's first bar and the bar the order was placed on
(TradingView computed that bar, so its order existed there too).
"""

from __future__ import annotations

import contextlib
import csv
import io
import json
import sys
import tempfile
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path
from unittest import mock

import run_strategy

DAY = 24 * 60 * 60 * 1000


def _utc_ms(y: int, m: int, d: int, hh: int = 0, mm: int = 0) -> int:
    return int(datetime(y, m, d, hh, mm, tzinfo=timezone.utc).timestamp() * 1000)


def _utc(ms: int) -> str:
    return datetime.fromtimestamp(ms / 1000.0, tz=timezone.utc).strftime("%Y-%m-%d %H:%M")


def _utc_plus_8(ms: int) -> str:
    """A trade-list stamp on the export's clock (inputs.json utc_plus_8)."""
    tz = timezone(timedelta(hours=8))
    return datetime.fromtimestamp(ms / 1000.0, tz=tz).strftime("%Y-%m-%d %H:%M")


# A gapless daily feed of 400 bars at 00:00 UTC. The script's counter starts on
# bar 300; nothing before it places an order.
FEED_FIRST = _utc_ms(2011, 1, 1)
FEED = [FEED_FIRST + i * DAY for i in range(400)]
FEED_LAST = FEED[-1]
COUNTER_START = FEED[300]
# (bar the limit entry is placed on, its fill bar, its exit bar) per cycle.
FIRST_CYCLE = (COUNTER_START, COUNTER_START + 6 * DAY, COUNTER_START + 11 * DAY)
SECOND_CYCLE = (COUNTER_START + 25 * DAY, COUNTER_START + 26 * DAY, COUNTER_START + 33 * DAY)
CYCLES = (FIRST_CYCLE, SECOND_CYCLE)
# A first computed bar on record: after the feed's first bar, before the order.
RECORDED_FIRST_BAR = FEED[100]


def _trade(entry_ms: int, exit_ms: int) -> dict:
    return {
        "is_long": True, "entry_time": entry_ms, "exit_time": exit_ms,
        "entry_price": 20.0, "exit_price": 20.5, "qty": 1.0,
        "pnl": 0.5, "pnl_pct": 2.5, "max_runup": 0.5, "max_drawdown": 0.0,
        "commission": 0.0, "entry_bar_index": 0, "exit_bar_index": 1,
        "open_at_end": False,
    }


class _GateRuleEngine:
    """Stands in for Strategy. A cycle's trade exists only when the engine's
    command gate admits the bar its entry was placed on: no start, or a bar at
    or after the start less one script interval (one bar here)."""
    calls: list[dict] = []
    declares_bar_magnifier = False

    def __init__(self, so_path: Path) -> None:
        self.lib = None

    def run(self, bars_csv: Path, params=None, **kwargs) -> dict:
        _GateRuleEngine.calls.append({"bars_csv": bars_csv, **kwargs})
        start = kwargs.get("trade_start_time_ms")
        trades = [_trade(fill, exit_) for placed, fill, exit_ in CYCLES
                  if start is None or placed >= start - DAY]
        return {
            "trades": trades,
            "trace": [], "trace_names": [],
            "net_profit": sum(t["pnl"] for t in trades),
            "input_bars_processed": 0,
        }


def _write_inputs(d: Path, *, recorded_first_bar: int | None) -> tuple[Path, Path]:
    feed = d / "feed.csv"
    with feed.open("w", encoding="utf-8") as f:
        f.write("timestamp,open,high,low,close,volume\n")
        for ts in FEED:
            f.write(f"{ts},20,21,19,20.5,100\n")
    with (d / "tv_trades.csv").open("w", encoding="utf-8-sig") as f:
        f.write("Trade number,Type,Date and time,Signal,Price USD\n")
        for n, (_, fill, exit_) in reversed(list(enumerate(CYCLES, start=1))):
            f.write(f"{n},Exit long,{_utc_plus_8(exit_)},X,20.5\n")
            f.write(f"{n},Entry long,{_utc_plus_8(fill)},L,20\n")
    provenance: dict = {"requestedRange": {"from": FEED_FIRST, "to": FEED_LAST}}
    if recorded_first_bar is not None:
        provenance["returnedRange"] = {"from": recorded_first_bar, "to": FEED_LAST}
    metrics = {
        "symbol": "TEST:DAILY", "interval": "1D",
        "from": _utc(FEED_FIRST)[:10], "to": _utc(FEED_LAST)[:10],
        "deepBacktesting": True, "rangeProvenance": provenance,
    }
    (d / "metrics.json").write_text(json.dumps(metrics), encoding="utf-8")
    (d / "inputs.json").write_text(json.dumps({"tv_trades_csv_tz": "utc_plus_8"}),
                                   encoding="utf-8")
    return feed, d / "engine_trades.csv"


def _run_main(strategy_dir: Path, feed: Path, out: Path) -> str:
    """Drive run_strategy.main() end to end with the engine stubbed out;
    returns everything it printed."""
    _GateRuleEngine.calls.clear()
    argv = ["run_strategy.py", str(strategy_dir), "--ohlcv", str(feed), "-o", str(out)]
    buf = io.StringIO()
    with mock.patch.object(run_strategy, "ensure_derived", lambda: None), \
            mock.patch.object(run_strategy, "find_strategy_lib",
                              lambda d, so_name="strategy.so": d / so_name), \
            mock.patch.object(run_strategy, "Strategy", _GateRuleEngine), \
            mock.patch.object(run_strategy, "REFERENCE_OHLCV", feed), \
            mock.patch.object(sys, "argv", argv), \
            contextlib.redirect_stdout(buf):
        rc = run_strategy.main()
    assert rc == 0, buf.getvalue()
    return buf.getvalue()


def _entry_rows(path: Path) -> list[str]:
    with path.open(encoding="utf-8") as f:
        return [r["Date and time"] for r in csv.DictReader(f)
                if r["Type"].startswith("Entry")]


class RestingFirstOrderGateTests(unittest.TestCase):
    def test_an_order_resting_before_the_signal_bar_keeps_the_first_trade(self) -> None:
        want = sorted(_utc(fill) for _, fill, _ in CYCLES)
        for name, recorded in (("no first computed bar on record", None),
                               ("first computed bar before the order", RECORDED_FIRST_BAR)):
            with self.subTest(name), tempfile.TemporaryDirectory() as tmp:
                d = Path(tmp)
                feed, out = _write_inputs(d, recorded_first_bar=recorded)
                printed = _run_main(d, feed, out)
                gates = [c.get("trade_start_time_ms") for c in _GateRuleEngine.calls]
                self.assertEqual(
                    sorted(_entry_rows(out)), want,
                    f"gate(s) {[None if g is None else _utc(g) for g in gates]}; the first "
                    f"entry was placed {_utc(FIRST_CYCLE[0])}\n{printed}")


if __name__ == "__main__":
    unittest.main()
