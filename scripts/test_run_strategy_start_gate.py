"""A market entry on the first computed bar fills on the next bar."""

import csv
import json
import os
import sys
import tempfile
import unittest
from datetime import datetime, timedelta, timezone
from pathlib import Path
from unittest.mock import patch

import run_strategy


class StartGateTests(unittest.TestCase):
    # Derived from a TradingView reference tape captured 2026-12-08; bars and prices here are invented.
    def test_first_market_fill_after_warmup(self):
        interval = 15 * 60_000
        bars = [interval * i for i in range(96, 104)]
        first_computed, first_fill = bars[3:5]
        # The runner reads an export without timezone metadata as UTC+8.
        export_clock = timezone(timedelta(hours=8))

        def stamp(ms, tz):
            return datetime.fromtimestamp(ms / 1000, tz).strftime("%Y-%m-%d %H:%M")

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            feed = root / "bars.csv"
            feed.write_text("timestamp,open,high,low,close,volume\n" + "".join(
                f"{ts},10,11,9,10,100\n" for ts in bars), encoding="utf-8")
            (root / "metrics.json").write_text(json.dumps({"rangeProvenance": {
                "requestedRange": {"from": first_computed, "to": bars[-1]},
                "returnedRange": {"from": first_computed, "to": bars[-1]},
            }}), encoding="utf-8")
            (root / "tv_trades.csv").write_text(
                "Trade number,Type,Date and time,Signal,Price\n"
                f"1,Exit long,{stamp(bars[-1], export_clock)},Open,10\n"
                f"1,Entry long,{stamp(first_fill, export_clock)},entry,10\n",
                encoding="utf-8")
            library = os.environ["PINEFORGE_START_GATE_MODULE"]
            argv = ["run_strategy.py", str(root), "--ohlcv", str(feed), "--so-name", library]
            with patch.object(sys, "argv", argv):
                rc = run_strategy.main()
            print(f"runner exit {rc} (want 0)")
            self.assertEqual(rc, 0)
            with (root / "engine_trades.csv").open(encoding="utf-8") as stream:
                entries = [row["Date and time"] for row in csv.DictReader(stream)
                           if row["Type"] == "Entry long"]
            want = [stamp(first_fill, timezone.utc)]
            print(f"engine entry fills {entries} (want {want})")
            self.assertEqual(entries, want)


if __name__ == "__main__":
    unittest.main()
