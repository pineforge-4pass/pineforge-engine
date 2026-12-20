"""A requested listing carries its own session dates across the runner boundary."""

import json
import tempfile
import unittest
from pathlib import Path

import run_strategy as rs
from test_run_strategy_requests import SLUG, _FakeLibrary, _chart, _manifest, _materialize, _sha, _strategy


def _pin(root, symbol, days):
    data = json.dumps({"schema": rs.SESSION_CALENDAR_SCHEMA, "symbol": symbol,
                       "sessions": days}).encode()
    path = root / _sha(data)
    path.write_bytes(data)
    return {"path": str(path), "sha256": _sha(data)}


class RequestCalendars(unittest.TestCase):
    def test_single_calendar_matches_the_run_symbol(self):
        cases = (
            ("X:ABC", None, "X:ABC", True),     # Both full: X:ABC = X:ABC.
            ("Y:ABC", "ABC", "X:ABC", False),   # Full name wins: Y:ABC != X:ABC.
            (None, "ABC", "ABC", True),         # Both bare: ABC = ABC.
            (None, "ABC", "X:ABC", True),       # ABC fits both X:ABC and Y:ABC: both end in ABC.
            ("X:ABC", None, "ABC", True),       # Bare file: X:ABC ends in ABC.
            (None, "XYZ", "ABC", False),        # Both bare: XYZ != ABC.
            (None, "XYZ", "X:ABC", False),      # Bare chart: XYZ != the ABC in X:ABC.
        )
        with tempfile.TemporaryDirectory() as tmp:
            for tickerid, chart, symbol, fits in cases:
                with self.subTest(tickerid=tickerid, chart=chart, symbol=symbol):
                    pin = _pin(Path(tmp), symbol, [[100, 200]])
                    env = {rs.SESSION_CALENDAR_ENV: pin["path"]}
                    if fits:
                        meta = rs._session_calendar_metadata(env, tickerid, chart)
                        self.assertEqual(meta["symbol_calendar_days"], 1)
                    else:
                        with self.assertRaisesRegex(ValueError, f"{symbol}.*{tickerid or chart}"):
                            rs._session_calendar_metadata(env, tickerid, chart)

    def test_calendar_follows_listing_and_installs_on_feed_key(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            doc = _manifest()
            chart = doc["probe"]["symbol"]
            key = doc["feeds"][0]["symbol"]
            doc["symbols"][key]["canonical"] = "TEST:AWAY"
            _materialize(root, doc)
            pins = {chart: _pin(root, chart, [[100, 200], [200, 300], [300, 400]]),
                    "TEST:AWAY": _pin(root, "TEST:AWAY", [[100, 180], [190, 390]])}
            env = {rs.REQUESTS_ROOT_ENV: str(root),
                   "PINEFORGE_RUN_SESSION_CALENDARS": json.dumps(pins)}
            requests = rs.load_probe_requests(root / SLUG, environ=env)
            fake = _FakeLibrary()
            result = _strategy(fake).run(_chart(root), probe_requests=requests)
            self.assertIn(("facts", key, "session_calendar", "100,180\n190,390\n"), fake.events)
            symbols = {s["symbol"]: s for s in result["probe_requests"]["symbols"]}
            self.assertEqual(symbols[key]["calendar_sha256"], pins["TEST:AWAY"]["sha256"])
            self.assertNotIn("calendar_sha256", symbols["SYN:GONE"])
            _, kwargs = rs.inputs_run_kwargs({}, root, _chart(root), env=env,
                                             chart_symbol=requests["chart_symbol"])
            self.assertEqual(kwargs["syminfo_metadata"]["symbol_calendar_open:2"], 300)
            self.assertEqual(rs._session_calendar_metadata(env, "TEST:OTHER"), {})

    def test_request_requires_matching_calendar_name_and_bytes(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            doc = _manifest()
            key = doc["feeds"][0]["symbol"]
            _materialize(root, doc)
            other = _pin(root, "TEST:OTHER", [[100, 200]])
            bad = dict(_pin(root, key, [[100, 200]]), sha256="0" * 64)
            for pin in (other, bad):
                env = {rs.REQUESTS_ROOT_ENV: str(root),
                       "PINEFORGE_RUN_SESSION_CALENDARS": json.dumps({key: pin})}
                with self.subTest(pin=pin), self.assertRaises(rs.RequestsManifestError):
                    rs.load_probe_requests(root / SLUG, environ=env)


if __name__ == "__main__":
    unittest.main()
