"""Requested bars handed to the engine at the chart's declared series origin."""

import contextlib
import hashlib
import json
import sys
import tempfile
import unittest
from datetime import datetime, timezone
from pathlib import Path
from unittest import mock

import run_strategy as rs
from test_run_strategy_range_end import (
    _FeedRecordingLibrary, _run_main, _write_metrics, _write_tape,
)
from test_run_strategy_requests import _FakeLibrary, _strategy


MINUTE = 60_000
DAY = 24 * 60 * MINUTE
WEEK = 7 * DAY
MONDAY = (4 + 743 * 7) * DAY
ORIGIN = MONDAY + 3 * DAY
STEP = 12 * MINUTE


def _bars(path, stamps):
    with path.open("w", encoding="utf-8") as stream:
        stream.write("timestamp,open,high,low,close,volume\n")
        for i, stamp in enumerate(stamps):
            stream.write(f"{stamp},41,47,38,{41 + i},17\n")
    return path


class RequestFeedStartTests(unittest.TestCase):
    def test_snapshot_cuts_rows_but_hashes_the_whole_file(self):
        stamps = [ORIGIN - STEP, ORIGIN, ORIGIN + STEP, ORIGIN + 2 * STEP]
        with tempfile.TemporaryDirectory() as tmp:
            path = _bars(Path(tmp) / "bars.csv", stamps)
            expected_ids = rs._load_bars(path)[2], hashlib.sha256(path.read_bytes()).hexdigest()
            for reader in ("numpy", "csv"):
                with self.subTest(reader=reader), contextlib.ExitStack() as stack:
                    if reader == "csv":
                        stack.enter_context(mock.patch.dict(sys.modules, {"numpy": None}))
                    for start, expected in ((ORIGIN, stamps[1:3]), (stamps[-1], [])):
                        with self.subTest(start=start):
                            bars, n, values_sha, file_sha, had_rows, *_ = rs._load_aux_bars_snapshot(
                                path, start_ms=start, before_ms=stamps[-1])
                            self.assertEqual([bar.timestamp for bar in bars[:n]], expected)
                            self.assertEqual((values_sha, file_sha), expected_ids)
                            self.assertTrue(had_rows)

    def test_returned_chart_open_bounds_both_auxiliary_and_all_native_feeds(self):
        stop = ORIGIN + 2 * DAY
        steps = {"aux": 2 * MINUTE, "finer": MINUTE // 2, "native 12": STEP, "native D": DAY}
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            chart = _bars(root / "chart.csv", [ORIGIN - STEP, ORIGIN, ORIGIN + STEP, stop])
            files = {key: _bars(root / f"{key}.csv", [ORIGIN - step, ORIGIN, ORIGIN + step, stop])
                     for key, step in steps.items()}
            (root / "inputs.json").write_text(json.dumps({
                "script_tf": "12", "input_tf": "12", "tv_trades_csv_tz": "utc",
                "tv_served_range_ms": {"from": ORIGIN - STEP, "to": stop},
                "aux_security_ohlcv_csv": files["aux"].name, "aux_security_input_tf": "2",
                "aux_security_finer_ohlcv_csv": files["finer"].name,
                "aux_security_finer_input_tf": "30S",
                "native_security_feeds": {tf: files[f"native {tf}"].name for tf in ("12", "D")},
            }), encoding="utf-8")
            _write_metrics(root / "metrics.json", {"symbol": "AAA:XXX", "rangeProvenance": {
                "requestedRange": {"from": ORIGIN - STEP, "to": stop},
                "returnedRange": {"from": ORIGIN, "to": stop}, "openTradeNumbers": [],
            }})
            entry = datetime.fromtimestamp((ORIGIN + STEP) / 1000, tz=timezone.utc)
            _write_tape(root / "tv_trades.csv", [
                (1, "Entry long", entry.strftime("%Y-%m-%d %H:%M"), "", "41")])
            lib = _FeedRecordingLibrary()
            strategy = _strategy(lib)
            with mock.patch.dict(rs.os.environ, {}, clear=True), \
                    mock.patch.object(strategy, "corpus_inputs", return_value={}), \
                    mock.patch.object(lib, "strategy_set_syminfo_metadata", create=True) as setter:
                _run_main(root, chart, root / "out.csv", [], strategy=lambda _: strategy)
            setter.assert_any_call(7, b"series_origin_ms", ORIGIN)
            self.assertEqual(lib.chart[0], ORIGIN - STEP)
            self.assertEqual(lib.requests, {key: [ORIGIN, ORIGIN + step]
                                            for key, step in steps.items()})

    def test_week_holding_the_origin_is_absent_unless_it_opens_there(self):
        stamps = [MONDAY, MONDAY + WEEK, MONDAY + 2 * WEEK]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            chart = _bars(root / "chart.csv", [ORIGIN, ORIGIN + STEP])
            feed = _bars(root / "weeks.csv", stamps)
            for origin, expected in ((ORIGIN, stamps[1:]), (MONDAY, stamps), (None, stamps)):
                with self.subTest(origin=origin):
                    lib = _FeedRecordingLibrary()
                    metadata = {} if origin is None else {rs.SERIES_ORIGIN_KEY: origin}
                    with mock.patch.object(lib, "strategy_set_syminfo_metadata", create=True):
                        _strategy(lib).run(chart, syminfo_metadata=metadata,
                                           native_security_feeds={"W": {"path": feed}})
                    self.assertEqual(lib.requests["native W"], expected)

    def test_populated_files_with_no_opens_after_the_cut_still_reach_the_setters(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            chart = _bars(root / "chart.csv", [ORIGIN, ORIGIN + STEP])
            feed = _bars(root / "early.csv", [ORIGIN - STEP])
            lib = _FeedRecordingLibrary()
            options = {"aux_security_ohlcv_csv": feed, "aux_security_input_tf": "2",
                       "aux_security_finer_ohlcv_csv": feed, "aux_security_finer_input_tf": "30S",
                       "native_security_feeds": {"12": {"path": feed}}}
            with mock.patch.object(lib, "strategy_set_syminfo_metadata", create=True):
                report = _strategy(lib).run(chart, syminfo_metadata={rs.SERIES_ORIGIN_KEY: ORIGIN},
                                            request_feed_before_ms=ORIGIN + STEP, **options)
            self.assertEqual(lib.requests, {"aux": [], "finer": [], "native 12": []})
            self.assertNotIn("aux_security_finer_no_rows_before_end", report)

    def test_other_symbol_keeps_matching_bars_closes_and_columns(self):
        opens = [ORIGIN - STEP, ORIGIN, ORIGIN + STEP]
        closes = [stamp + STEP for stamp in opens]
        columns = [*rs._REQUESTS_FEED_BASE_COLUMNS, "depth"]
        data = (",".join(columns) + "\n" + "".join(
            f"{stamp},{close},41,47,38,43,{17 + i},{69 - i}\n"
            for i, (stamp, close) in enumerate(zip(opens, closes)))).encode()
        bars, close_ms, count, extras = rs._parse_requests_feed(data, columns, "fixture", "AAA:YYY")
        digest = hashlib.sha256(data).hexdigest()
        requests = {"manifest": "requests.json", "manifest_sha256": digest,
                    "slug": "sample", "probe_id": "sample", "window": {},
                    "symbols": [], "recorded": [], "libraries": [], "feeds": [{
                        "symbol": "AAA:YYY", "timeframe": "12", "bars": count,
                        "bar_array": bars, "close_ms": close_ms, "extras": extras,
                        "sha256": digest, "bytes": len(data), "columns": ["depth"],
                    }]}
        with tempfile.TemporaryDirectory() as tmp:
            chart = _bars(Path(tmp) / "chart.csv", [ORIGIN, ORIGIN + STEP])
            for origin, first in ((ORIGIN, 1), (opens[-1] + STEP, 3), (None, 0)):
                with self.subTest(origin=origin):
                    lib = _FakeLibrary()
                    metadata = {} if origin is None else {rs.SERIES_ORIGIN_KEY: origin}
                    with mock.patch.object(lib, "strategy_set_syminfo_metadata", create=True):
                        report = _strategy(lib).run(chart, syminfo_metadata=metadata,
                                                    syminfo_strings={"tickerid": "AAA:XXX"},
                                                    probe_requests=requests)
                    self.assertIn(("feed", "AAA:YYY", "12", count - first, opens[first:],
                                   closes[first:], [17, 18, 19][first:]), lib.events)
                    self.assertIn(("column", "AAA:YYY", "12", "depth", [69, 68, 67][first:]),
                                  lib.events)
                    source = report["probe_requests"]["feeds"][0]
                    self.assertEqual((source["bars"], source["sha256"]), (count, digest))


if __name__ == "__main__":
    unittest.main()
