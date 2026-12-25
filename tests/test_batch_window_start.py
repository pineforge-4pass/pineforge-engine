# SPDX-License-Identifier: Apache-2.0
"""A window may start inside a chart bar. Both runners plan it with the built planner.

docs/pages/public-contract.md: "A range that starts inside a bar begins with the next whole bar,
and the warm-up bars are the ones right before it, the cut bar last; without a warm-up the cut
bar is not run", and "The rows from there to the end are fed".
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile

from test_batch_aux_security import HEADER, MINUTE, START, bar, invoke
import test_native_run_bytes as proof

# Minutes since 00:00. There is one row a minute, a chart bar has 60, the window ends at 06:00.
END = 360
CASES = {
    # Warm-up 02:00 and 03:00, window 04:00 and 05:00: 4 * 60 = 240 rows, all of 360 - 120. The
    # curve has 03:01, 04:00 and 05:00.
    # expectation corrected: trimmed 60 -> 120, because the cut 03:00 bar is the last warm-up bar.
    "cut": dict(rows=360, start=181, warmup=2, trimmed=120, fed=240, last=359, curve=[181, 240, 300]),
    # Without warm-up the first row kept is 04:00: 360 - 240 = 120.
    "no_warmup": dict(rows=360, start=181, warmup=0, trimmed=240, fed=120, last=359,
                      curve=[181, 240, 300]),
    # The rows end at 03:29. No window bar: the warm-up is 02:00 and the 30 rows of 03:00, which
    # is 60 + 30 = 90, all of 210 - 120, and the last of them is 03:29.
    # expectation corrected: trimmed 60 -> 120, fed 120 -> 90 and last 02:59 -> 03:29, because the
    # cut 03:00 bar is the last warm-up bar.
    "empty": dict(rows=210, start=181, warmup=2, trimmed=120, fed=90, last=209, curve=[181]),
    # A start on an open cuts nothing: (2 + 3) * 60 = 300 rows count, all of 360 - 60.
    "aligned": dict(rows=360, start=180, warmup=2, trimmed=60, fed=300, last=359,
                    curve=[180, 180, 240, 300]),
    # The made-up planner trims one of two rows and still counts two.
    "overfed": dict(rows=2, start=0, warmup=0),
}


def refused(runner, planner, made_up, options, prefix):
    # The runner takes the planner from its own install tree, so a copy of it finds the made-up one.
    build = runner.parents[1]
    for source, place in ((runner, runner), (made_up, planner)):
        target = prefix / place.relative_to(build)
        target.parent.mkdir(parents=True)
        shutil.copy2(source, target)
    failure = json.loads(invoke([prefix / runner.relative_to(build), *options], 1))
    assert (failure["code"], failure["error"]) == (
        "engine_invariant", "the plan breaks the wire's counting equalities"), failure


def run(case, runner, module, planner, made_up, work):
    plan = CASES[case]
    rows = [(START + i * MINUTE, 100 + i) for i in range(plan["rows"])]
    chart, inventory = work / "chart.csv", work / "inventory.json"
    chart.write_text(HEADER + "".join(bar(*row) for row in rows), encoding="utf-8")
    inventory.write_text(json.dumps({
        "schema": "pineforge-request-feed-inventory/v1", "source_sha256": "0" * 64,
        "artifact_sha256": hashlib.sha256(module.read_bytes()).hexdigest(),
        "primary_chart_timeframe": "60", "entries": [],
    }), encoding="utf-8")
    options = [str(value) for value in (
        "--so", module, "--ohlcv", chart, "--input-tf", 1, "--script-tf", 60,
        "--inputs", json.dumps({"shape": "zero"}), "--run-id", "window-start",
        "--report-policy", "selected-window/v1", "--request-feed-inventory", inventory,
        "--fed-start-ms", START, "--window-start-ms", START + plan["start"] * MINUTE,
        "--window-end-ms", START + END * MINUTE, "--preroll-bars", plan["warmup"])]
    if case == "overfed":
        return refused(runner, planner, made_up, options, work / "prefix")

    # The same bytes from both runners: the rows given to the engine, the report and the phases.
    os.environ["PINEFORGE_REPLAY_RQ_PLANNER"] = str(planner)
    proof.pair(runner, options, work / "pair")
    side = work / "pair" / "native"
    report = json.loads((side / "stdout.json").read_bytes())
    handed, = [line for line in (side / "handoff.txt").read_text().splitlines()
               if line.startswith("chart total ")]
    window = report["report_window"]
    actual = {
        "supplied": window["counts"]["supplied_input_bars"],
        "trimmed": window["preroll"]["trimmed_input_bars"],
        "fed": window["counts"]["fed_input_bars"],
        "bars": report["input"]["bars"],
        "last": report["input"]["last_ts"],
        "curve": [point["time_ms"] for point in report["equity_curve"]],
        "trades": report["trades"],
        "handed": handed,
        "digest": window["feed"]["evaluated_source_values_sha256"],
    }
    # Every row from the trim on, as the engine reads it: four prices, a volume of 1, the time.
    given = rows[plan["trimmed"]:]
    raw = b"".join(struct.pack("<5dq", price, price, price, price, 1, stamp) for stamp, price in given)
    expected = {
        "supplied": len(rows), "trimmed": plan["trimmed"], "fed": plan["fed"], "bars": plan["fed"],
        "last": START + plan["last"] * MINUTE,
        "curve": [START + minute * MINUTE for minute in plan["curve"]],
        "trades": [],
        "handed": f"chart total {len(given)} {hashlib.sha256(raw).hexdigest()}",
        "digest": hashlib.sha256(b"pineforge:ohlcv:barc-le:v1\0" + raw).hexdigest(),
    }
    assert actual == expected, (actual, expected)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
