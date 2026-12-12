"""Additional request feeds reach the engine in descending period order.

Derived, not measured: no TradingView recording pins the values below. They
follow from the feed rule declared with strategy_set_aux_security_feed_at in
pineforge.h: each feed is strictly finer than the one before and divides its
period, and a plain lower timeframe request reads the coarsest feed that
divides its period.
"""

import tempfile
import unittest
from pathlib import Path

import run_strategy as rs
from test_run_strategy_aux_feed import _FakeLibrary, _strategy, _write_bars


class SlotLibrary(_FakeLibrary):
    def strategy_set_aux_security_feed_at(self, _state, slot, bars, count, tf):
        self.events.append((slot, tf.decode(), [bars[i].close for i in range(count)]))
        return 0


class AuxiliarySlotTests(unittest.TestCase):
    def test_sorted_slots_keep_their_own_snapshot_and_cutoff(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            chart = root / "chart.csv"
            _write_bars(chart, [42.0], 900_000)
            _write_bars(root / "minute.csv", [10.0])
            _write_bars(root / "early.csv", [20.0], 15_000)
            _write_bars(root / "late.csv", [30.0, 31.0], 5_000)
            _write_bars(root / "fine.csv", [40.0, 41.0], 1_000)
            params = {
                "aux_security_ohlcv_csv": "minute.csv", "aux_security_input_tf": "1",
                "aux_security_finer_ohlcv_csv": "early.csv",
                "aux_security_finer_input_tf": "15S",
                "aux_security_feeds": [
                    {"input_tf": "1S", "ohlcv_csv": "fine.csv"},
                    {"input_tf": "5S", "ohlcv_csv": "late.csv"},
                ],
            }
            _, kwargs = rs.inputs_run_kwargs(params, root, chart)
            self.assertEqual(rs.corpus_input_values(params, declared_input_names=()), {})
            fake = SlotLibrary()
            cutoff = int((root / "late.csv").read_text().splitlines()[2].split(",")[0])
            report = _strategy(fake).run(chart, request_feed_before_ms=cutoff, **kwargs)
            self.assertEqual(fake.events[1:], [
                ("aux", 1, "1", [10.0]), ("finer", 1, "15S", [20.0]),
                (2, "5S", [30.0]), (3, "1S", [40.0, 41.0]), ("run", 1, [42.0]),
            ])
            runtime = rs.build_runtime_provenance(report, None)["aux_security_feeds"]
            self.assertEqual([item["input_tf"] for item in runtime], ["5S", "1S"])
            for item, path in zip(runtime, ["late.csv", "fine.csv"]):
                self.assertEqual(item["source_path"], str((root / path).resolve()))
                self.assertEqual(item["source_file_sha256"], rs._sha256_file(root / path))
                self.assertEqual(len(item["source_values_sha256"]), 64)
            with self.assertRaisesRegex(RuntimeError, "lacks .*auxiliary"):
                _strategy(_FakeLibrary()).run(chart, **kwargs)
            _write_bars(root / "fine.csv", [99.0], 1_000)
            with self.assertRaisesRegex(RuntimeError, "changed after metadata resolution"):
                _strategy(fake).run(chart, **kwargs)


if __name__ == "__main__":
    unittest.main()
