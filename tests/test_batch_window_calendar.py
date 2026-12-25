# SPDX-License-Identifier: Apache-2.0
"""A range on a daily, weekly or monthly chart, through both batch runners.

docs/pages/public-contract.md: "A range that starts inside a bar begins with the next whole bar,
and the warm-up bars are the ones right before it, the cut bar last; without a warm-up the cut
bar is not run". The counts below follow from the rows by that rule.
"""
import hashlib
import json
import os
from pathlib import Path
import struct
import sys
import tempfile

from test_batch_aux_security import HEADER, START, bar, invoke
import test_native_run_bytes as proof

HOUR = 3_600_000
DAY = 24 * HOUR


def hourly(days):
    return [START + i * HOUR for i in range(days * 24)]


def daily(days):
    return [START + i * DAY for i in range(days)]


def session_day(day):
    """The open of the 17:00-16:00 Chicago session of January `day`, 2024."""
    return START + (day - 2) * DAY + 23 * HOUR


def night():
    return [session_day(day) + hour * HOUR for day in range(8, 13) for hour in range(23)]


CASES = {
    # The start cuts day 1, which is the one bar of warm-up. Days 2 to 4 are the range.
    "day": dict(rows=hourly(5), input="60", chart="1D", spelled="D", warmup=1, trimmed=24, fed=96,
                start=START + DAY + 3 * HOUR, end=START + 5 * DAY, fed_start=START,
                opens=[START + 2 * DAY, START + 3 * DAY, START + 4 * DAY]),
    # Without warm-up the first row kept is the first of day 2.
    "day_no_warmup": dict(rows=hourly(5), input="60", chart="D", spelled="D", warmup=0,
                          trimmed=48, fed=72, start=START + DAY + 3 * HOUR, end=START + 5 * DAY,
                          fed_start=START,
                          opens=[START + 2 * DAY, START + 3 * DAY, START + 4 * DAY]),
    # The start cuts week 1, which is the one bar of warm-up. Weeks 2 and 3 are the range.
    "week": dict(rows=daily(28), input="1D", chart="1W", spelled="W", warmup=1, trimmed=7, fed=21,
                 start=START + 9 * DAY, end=START + 28 * DAY, fed_start=START,
                 opens=[START + 14 * DAY, START + 21 * DAY]),
    # The start cuts January; February and March are the range.
    "month": dict(rows=daily(91), input="1D", chart="1M", spelled="1M", warmup=0, trimmed=31,
                  fed=60, start=START + 9 * DAY, end=START + 91 * DAY, fed_start=START,
                  opens=[START + 31 * DAY, START + 60 * DAY]),
    # A night market: the start cuts the session of the 9th, which is the one bar of warm-up. The
    # range begins with the next one.
    "night": dict(rows=night(), input="60", chart="1D", spelled="D", warmup=1, trimmed=23, fed=92,
                  start=session_day(9) + 3 * HOUR, end=session_day(13), fed_start=session_day(8),
                  opens=[session_day(10), session_day(11), session_day(12)],
                  zone="America/Chicago", session="1700-1600"),
}


def write_chart(path, stamps, first=0):
    path.write_text(HEADER + "".join(bar(stamp, 100 + first + i) for i, stamp in enumerate(stamps)),
                    encoding="utf-8")


def pair(runner, options, place):
    proof.pair(runner, options, place)
    return json.loads((place / "native" / "stdout.json").read_bytes())


def run(case, runner, module, planner, work):
    plan = CASES[case]
    rows = plan["rows"]
    chart, inventory = work / "chart.csv", work / "inventory.json"
    write_chart(chart, rows)
    inventory.write_text(json.dumps({
        "schema": "pineforge-request-feed-inventory/v1", "source_sha256": "0" * 64,
        "artifact_sha256": hashlib.sha256(module.read_bytes()).hexdigest(),
        "primary_chart_timeframe": plan["spelled"], "entries": [],
    }), encoding="utf-8")
    common = ["--so", module, "--input-tf", plan["input"], "--script-tf", plan["chart"],
              "--run-id", "window-calendar"]
    if "zone" in plan:
        info = work / "syminfo.json"
        info.write_text(json.dumps({"syminfo": {
            "mintick": 1, "pointvalue": 1, "timezone": plan["zone"], "session": plan["session"],
        }}), encoding="utf-8")
        common += ["--syminfo", info, "--chart-tz", plan["zone"]]
    else:
        common += ["--inputs", json.dumps({"shape": "ordinary"})]
    options = [str(value) for value in (
        *common, "--ohlcv", chart,
        "--report-policy", "selected-window/v1", "--request-feed-inventory", inventory,
        "--fed-start-ms", plan["fed_start"], "--window-start-ms", plan["start"],
        "--window-end-ms", plan["end"], "--preroll-bars", plan["warmup"])]

    os.environ["PINEFORGE_REPLAY_RQ_PLANNER"] = str(planner)
    report = pair(runner, options, work / "pair")
    side = work / "pair" / "native"
    handed, = [line for line in (side / "handoff.txt").read_text().splitlines()
               if line.startswith("chart total ")]
    window = report["report_window"]
    actual = {
        "supplied": window["counts"]["supplied_input_bars"],
        "trimmed": window["preroll"]["trimmed_input_bars"],
        "fed": window["counts"]["fed_input_bars"],
        "window_bars": window["counts"]["window_script_bars"],
        "chart": window["feed"]["script_tf"],
        "last": report["input"]["last_ts"],
        "curve": [point["time_ms"] for point in report["equity_curve"]],
        "handed": handed,
    }
    given = [(stamp, 100 + i) for i, stamp in enumerate(rows)][plan["trimmed"]:]
    raw = b"".join(struct.pack("<5dq", price, price, price, price, 1, stamp) for stamp, price in given)
    expected = {
        "supplied": len(rows), "trimmed": plan["trimmed"], "fed": plan["fed"],
        "window_bars": len(plan["opens"]), "chart": plan["spelled"], "last": rows[-1],
        "curve": [plan["start"], *plan["opens"]],
        "handed": f"chart total {len(given)} {hashlib.sha256(raw).hexdigest()}",
    }
    assert actual == expected, (actual, expected)

    if case == "day_no_warmup":
        # The same strategy over the rows cut by hand, without a range, trades the same.
        cut = work / "cut.csv"
        write_chart(cut, rows[plan["trimmed"]:], plan["trimmed"])
        by_hand = pair(runner, [str(value) for value in (*common, "--ohlcv", cut)], work / "hand")
        assert report["trades"], report["trades"]
        assert report["trades"] == by_hand["trades"], (report["trades"], by_hand["trades"])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
