# SPDX-License-Identifier: Apache-2.0
"""A new ledger keeps a sum for each part that its identity is made of, and what changes at a start changes the sum of
its own part alone. By that a ledger that refuses a start names what this start has otherwise (runner/README.md, "The
saved state").

  python3 tests/test_ledger_identity_parts.py PINEFORGE-LIVE LIBRARY

LIBRARY is native_live_declared_strategy.cpp, which says of itself what the environment holds.
"""
import hashlib
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from native_live_chart_input_e2e import chart_rows, config_args, config_for
from native_live_report_e2e import write_csv
from test_native_live_declared_settings import declare

NAMES = {"schema_version", "library", "module", "warmup", "facts", "listed_days", "settings", "webhook"}
# Made-up prices of Friday, 7 March 2025, and of the Monday behind it, 26 bars of 15 minutes each.
BARS = chart_rows("15", session=True)[:52]
NEW_YORK = config_for("15", session=True)


def main():
    program, library = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix="ledger-parts-") as temporary:
        root = Path(temporary)
        feed = root / "feed.jsonl"
        feed.write_text("")

        def start(ledger, name, *options, strategy=library, rows=BARS, config=NEW_YORK):
            warmup = root / f"{name}.csv"
            write_csv(warmup, rows)
            command = [program, "run", "--strategy", strategy, "--warmup", warmup, "--feed", feed, "--ledger", ledger,
                       "--mode", "bars", *config_args(config), *options]
            return subprocess.run(list(map(str, command)), text=True, capture_output=True)

        def begun(name, *options, **others):
            """The identity of the ledger that this start leaves, and its parts."""
            ledger = root / f"{name}.sqlite"
            result = start(ledger, name, *options, **others)
            assert result.returncode == 0, (name, result.stderr)
            with sqlite3.connect(ledger) as store:
                assert "identity_parts" in [row[1] for row in store.execute("PRAGMA table_info(metadata)")], (
                    "the ledger doesn't say what its identity is made of")
                identity, parts = store.execute("SELECT identity, identity_parts FROM metadata").fetchone()
            return identity, json.loads(parts)

        declare()
        own, plain = begun("plain")
        assert plain.keys() == NAMES and plain["schema_version"] == "pineforge-ledger-identity-parts/v1", plain
        assert plain["library"] == hashlib.sha256(library.read_bytes()).hexdigest(), plain
        assert plain["warmup"] == hashlib.sha256((root / "plain.csv").read_bytes()).hexdigest(), plain
        # A second start with the same ledger leaves it as it is.
        assert begun("plain") == (own, plain)

        def turns(expected, name, *options, **others):
            """Another start has another sum for these parts alone, and another identity with them."""
            identity, parts = begun(name, *options, **others)
            assert parts.keys() == plain.keys(), (name, parts)
            assert {part for part in parts if parts[part] != plain[part]} == expected, (name, parts, plain)
            assert (identity != own) == bool(expected), name
            # The first ledger refuses this start and names these parts. Where none differs the start goes through.
            result = start(root / "plain.sqlite", name, *options, **others)
            named = result.stderr.partition("; what this start has otherwise than the ledger's run: ")[2]
            assert (result.returncode, named.strip()) == (int(bool(expected)), ", ".join(sorted(expected))), (
                name, result.stderr)

        # The system reads nothing behind the end of a library, so this copy is the same strategy.
        copy = root / "copy.so"
        copy.write_bytes(library.read_bytes() + b"\0")
        turns({"library"}, "library", strategy=copy)
        turns({"warmup"}, "warmup", rows=BARS[:-1])
        turns({"facts"}, "fact", "--syminfo", "sector=water")
        turns({"facts"}, "zone", config={**NEW_YORK, "timezone": "America/Detroit"})  # the clock of New York
        for number, option in enumerate((("--name", "other"), ("--input", "Below=0"), ("--order-events",),
                                         ("--ratio-interval", "2"))):
            turns({"settings"}, f"setting-{number}", *option)
        turns({"settings"}, "override", config={**NEW_YORK, "overrides": [["slippage", "2"]]})
        turns({"webhook"}, "webhook", "--webhook-url", "http://127.0.0.1:1/unused", "--allow-insecure-http")
        # Friday's own hours are the usual ones. A day that lies ahead of the run is no part of its identity.
        turns({"listed_days"}, "day", "--syminfo", "session_corrections=20250307=0930-1600")
        turns(set(), "day-ahead", "--syminfo", "session_holidays=20250418")
        declare(fill_orders_on_standard_ohlc=True)
        turns({"module"}, "module")
    print("a ledger says what its identity is made of, and names what a refused start has otherwise PASS")


if __name__ == "__main__":
    main()
