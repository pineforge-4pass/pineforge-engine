# SPDX-License-Identifier: Apache-2.0
"""The live runner's order messages for a lot with units below zero.

Such units go out as that many contracts the other way. After every bar the
contracts bought less those sold make the position the engine reports.

usage: test_native_live_units_below_zero.py pineforge-live STRATEGY
"""
import contextlib
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

START = 1_704_067_200_000
MINUTE = 60_000
# Every bar reaches the waiting entries at 95 and 105. The other orders fill at its open.
PRICES = (100, 110, 90, 100)

# The messages of each live bar and the position after it, under a limit of 10 units.
# A message: the name of its lot, then leg, action, contracts and reduce_only.
EXPECTED = [
    # Long. 6 + 6 = 12.
    ([("A", "entry", "buy", 6, False), ("B", "entry", "buy", 6, False)], 12),
    # The next entry gets 10 - 12 = -2 units. It sells 2.
    ([("C", "entry", "sell", 2, False)], 10),
    # The exit of that lot buys 2. The position grows: 10 + 2 = 12.
    ([("C", "exit", "buy", 2, False)], 12),
    # 12 - 6 - 6 = 0.
    ([("A", "exit", "sell", 6, True), ("B", "exit", "sell", 6, True)], 0),
    # Short: the same with the other side in every message.
    ([("A", "entry", "sell", 6, False), ("B", "entry", "sell", 6, False)], -12),
    ([("C", "entry", "buy", 2, False)], -10),
    ([("C", "exit", "sell", 2, False)], -12),
    ([("A", "exit", "buy", 6, True), ("B", "exit", "buy", 6, True)], 0),
]


def run(command, ledger):
    """The report after each bar, and each bar's orders as the messages show them."""
    done = subprocess.run([*command, "--ledger", ledger], capture_output=True, text=True)
    assert done.returncode == 0, done.stderr
    *reports, _ = map(json.loads, done.stdout.splitlines())  # the summary comes last
    assert len(reports) == len(EXPECTED), len(reports)
    orders = [[] for _ in EXPECTED]
    with contextlib.closing(sqlite3.connect(ledger)) as store:
        for bar, payload in store.execute("SELECT input_index, payload FROM events ORDER BY ordinal"):
            orders[bar].append(json.loads(payload)["order"])
    return reports, orders


def held(report):
    """The engine's position: the sum of its open lots."""
    return sum(row["qty"] if row["is_long"] else -row["qty"]
               for row in report["report"]["trades"] if row["open_at_end"])


def main():
    runner, strategy = sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix="pf-live-below-zero-") as directory:
        folder = Path(directory)
        warmup, feed, routes = (folder / name for name in ("warmup.csv", "feed.jsonl", "routes.json"))
        bars = [(START + index * MINUTE, *PRICES, 1) for index in range(1 + len(EXPECTED))]
        warmup.write_text("timestamp,open,high,low,close,volume\n" + ",".join(map(str, bars[0])) + "\n")
        fields = ("ts_open", "o", "h", "l", "c", "v")
        feed.write_text("".join(
            json.dumps({"type": "bar", "bar": dict(zip(fields, bar))}) + "\n" for bar in bars[1:]))
        routes.write_text(json.dumps(
            {"schema_version": 1, "default_target": None, "targets": {}, "rules": []}))
        command = [runner, "run", "--strategy", strategy, "--warmup", warmup, "--feed", feed,
                   "--mode", "bars", "--script-tf", "1", "--symbol", "TEST:MOCK",
                   "--syminfo", "qty_step=1", "--report-jsonl=full"]
        for form, options in (("v1", []), ("v2", ["--webhook-routes", routes])):
            reports, orders = run([*command, *options], folder / f"{form}.sqlite3")
            names, total = {}, 0
            for bar, (messages, position) in enumerate(EXPECTED):
                where = f"{form}, live bar {bar + 1}"
                found = []
                for order in orders[bar]:
                    total += order["contracts"] if order["action"] == "buy" else -order["contracts"]
                    lot = order["entry_incarnation"]  # an exit has the number of its entry
                    if order["leg"] == "entry":
                        names[lot] = order["id"]
                    found.append((names[lot], order["leg"], order["action"], order["contracts"],
                                  order["reduce_only"]))
                    if form == "v2":  # it also names the leg again and the side of the lot
                        side = "long" if bar < 4 else "short"
                        assert (order["kind"], order["side"]) == (order["leg"], side), (where, order)
                engine = held(reports[bar])
                assert total == engine, f"{where}: the messages make {total}, the engine holds {engine}"
                assert (sorted(found), engine) == (messages, position), (where, found, engine)
    print("PASS messages for units below zero: long and short, both forms, equal to the engine's position")


if __name__ == "__main__":
    main()
