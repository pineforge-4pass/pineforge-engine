# SPDX-License-Identifier: Apache-2.0
"""A range takes every chart, request, market and file that a run without one takes.

docs/pages/public-contract.md: "A range over all supplied bars gives the trades of the run without
a range." Both programs run the range with the built planner and write the same bytes. No inventory
of the requests is given.
"""
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile

from test_batch_aux_security import HEADER, MINUTE, START, bar, invoke
import test_native_run_bytes as proof

sys.path.insert(0, str(proof.REFERENCE.parent))
import pf_bars  # noqa: E402

HOUR, DAY = 60 * MINUTE, 1440 * MINUTE


def steps(length):
    return [START + i * length for i in range(7)]


# The chart's timeframe, a smaller one with its length, and the opens of six chart bars and of the
# one after them. START is Monday, 1 January 2024, 00:00 UTC. The months from January to June have
# 31, 29, 31, 30, 31 and 30 days.
CHARTS = {
    "day": ("1D", "60", HOUR, steps(DAY)),
    "3_days": ("3D", "60", HOUR, steps(3 * DAY)),
    "week": ("1W", "1D", DAY, steps(7 * DAY)),
    "month": ("1M", "1D", DAY, [START + days * DAY for days in (0, 31, 60, 91, 121, 152, 182)]),
    "45_minutes": ("45", "15", 15 * MINUTE, steps(45 * MINUTE)),
    "10_minutes": ("10", "5", 5 * MINUTE, steps(10 * MINUTE)),
}
# Every row of chart bar i has the price PRICES[i]. The first close to rise is that of bar 1, so
# the entry fills at the open of bar 2. The first to fall after it is that of bar 3, so the exit
# fills at the open of bar 4.
PRICES = (103, 104, 105, 102, 101, 101)

# A chart of 15 minutes over 16 hours. Every row of hour h has the price HOURS[h].
HOURS = (105, 104, 103, 104, 105, 106, 107, 106, 102, 102, 102, 102, 101, 101, 101, 101)
REQUESTS = {
    # By the hour the first close to rise is that of hour 3 (103, 104), and the first to fall
    # after it is that of hour 7 (107, 106). In at 04:00, out at 08:00.
    "request_60": ("60", 4, 8),
    # By four hours the closes are 104, 106, 102 and 101. In at 08:00, out at 12:00.
    "request_240": ("240", 8, 12),
}


def trades(report):
    return [(t["entry_time"], t["entry_price"], t["exit_time"], t["exit_price"], t["qty"])
            for t in report["trades"]]


def compare(runner, module, rows, options, ranges, end, expected, work, packed=None):
    """The run without a range, then each (start, warm-up bars, bars inside) of `ranges`. The
    chart is a text file, or a binary one of the timeframe `packed`. Returns what the report of
    each range says about it."""
    work.mkdir()
    chart = work / "chart.csv"
    chart.write_text(HEADER + "".join(bar(*row) for row in rows), encoding="utf-8")
    source = ["--ohlcv", chart]
    if packed:
        source = ["--ohlcv-bin", chart.with_suffix(".bin")]
        pf_bars.convert_csv(chart, source[1], symbol="TEST:CHART", tf=packed)
    command = [str(value) for value in ("--so", module, *source, "--run-id", "range", *options)]
    whole = trades(json.loads(invoke([runner, *command], 0)))
    assert whole == expected, (whole, expected)
    said = []
    for start, warmup, inside in ranges:
        place = work / f"warmup{warmup}"
        proof.pair(runner, command + [
            "--report-policy", "selected-window/v1", "--fed-start-ms", str(START),
            "--window-start-ms", str(start), "--window-end-ms", str(end),
            "--preroll-bars", str(warmup)], place)
        report = json.loads((place / "native" / "stdout.json").read_bytes())
        counts = report["report_window"]["counts"]
        actual = (counts["window_script_bars"], counts["fed_script_bars"], trades(report))
        assert actual == (inside, warmup + inside, whole), (actual, inside, warmup, whole)
        said.append(report["report_window"])
    return said


def six_bars(runner, module, options, opens, rows, work, warmup=0, **form):
    """A range over the six bars of PRICES and `warmup` bars before them, and one that starts a
    bar later."""
    expected = [(opens[2], PRICES[2], opens[4], PRICES[4], 1)]
    return compare(runner, module, rows, options, [(opens[0], warmup, 6), (opens[1], warmup + 1, 5)],
                   opens[6], expected, work, **form)


def other_zone(runner, module, work):
    """A market with New York hours under a chart in Tokyo's zone. In January the hours from 09:30
    to 16:00 are 14:30 to 21:00 UTC. They hold two bars of four hours, from 14:30 and from 18:30."""
    half = 30 * MINUTE
    opens = [START + day * DAY + (29 + bars) * half for day in (1, 2, 3, 4) for bars in (0, 8)][:7]
    own = list(zip(opens, PRICES))
    # The first bar of a day has eight half hours, the second five.
    smaller = [(first + k * half, price) for i, (first, price) in enumerate(own)
               for k in range(5 if i % 2 else 8)]
    market = {"timezone": "America/New_York", "session": "0930-1600"}
    facts = work / "market.json"
    facts.write_text(json.dumps(market), encoding="utf-8")
    for input_tf, rows in (("240", own), ("30", smaller)):
        options = ["--input-tf", input_tf, "--script-tf", 240, "--syminfo", facts, "--chart-tz", "Asia/Tokyo"]
        for said in six_bars(runner, module, options, opens, rows, work / input_tf):
            assert said["calendar"] == market, said["calendar"]


def binary_chart(runner, module, work):
    """The same rows as text and as a binary file. Only the hash of the file differs."""
    opens = steps(15 * MINUTE)
    text, packed = (six_bars(runner, module, ["--input-tf", 15, "--script-tf", 15], opens,
                             list(zip(opens, PRICES)), work / name, packed=form)
                    for name, form in (("text", None), ("packed", "15")))
    digest = hashlib.sha256((work / "packed" / "chart.bin").read_bytes()).hexdigest()
    for said in text:
        assert said["feed"]["source_bytes_sha256"] != digest
        said["feed"]["source_bytes_sha256"] = digest
    assert text == packed, (text, packed)
    probe = json.loads(invoke([str(runner), "--so", str(module), "--capabilities-json"], 0))
    assert probe["capabilities"]["selected_window_bars_bin_version"] == 1, probe


def long_warmup(runner, module, work):
    """5001 more bars of one minute stand before the six, all with the price of the first."""
    before = 5001
    opens = [START + (before + i) * MINUTE for i in range(7)]
    rows = [(START + i * MINUTE, PRICES[0]) for i in range(before)] + list(zip(opens, PRICES))
    six_bars(runner, module, ["--input-tf", 1, "--script-tf", 1], opens, rows, work / "chart", before)


def cut_end(runner, module, work):
    """The range ends two minutes after its last bar opens. That bar is whole, so the position
    opened in it is marked with its close, and the balance falls with its second row."""
    # Six bars of 10 minutes, two rows each. They close at 103, 104, 105, 102, 104 and 98.
    step = 5 * MINUTE
    prices = (103, 103, 104, 104, 105, 105, 102, 102, 104, 104, 106, 98)
    rows = [(START + i * step, price) for i, price in enumerate(prices)]
    # In at 105 and out at 104 loses 1. In again at the last bar's open of 106, it loses 8 more.
    expected = [(START + 4 * step, 105, START + 8 * step, 104, 1),
                (START + 10 * step, 106, START + 10 * step, 98, 1)]
    compare(runner, module, rows, ["--input-tf", 5, "--script-tf", 10],
            [(START, 0, 6), (START + 2 * step, 1, 5)], START + 10 * step + 2 * MINUTE, expected,
            work / "chart")
    report = json.loads((work / "chart" / "warmup0" / "native" / "stdout.json").read_bytes())
    fall = report["metrics"]["equity"]["max_equity_drawdown"]
    assert fall == 9, fall


# From 09:30 to 16:00, Monday to Friday.
HOURS_OF_WEEKDAYS = {"timezone": "UTC", "session": "0930-1600:23456"}


def at_opening(year_day):
    """09:30 on this day of 2024. Its days 1 and 32 are Monday, 1 January, and 1 February."""
    return START + (year_day - 1) * DAY + 9 * HOUR + 30 * MINUTE


def listed_days(runner, module, work):
    """Bars of a week from daily ones. The last Friday is listed as a day off, so the last week
    ends with its Thursday."""
    opens = [at_opening(1 + 7 * week) for week in range(7)]
    rows = [(at_opening(1 + 7 * week + day), price) for week, price in enumerate(PRICES)
            for day in range(4 if week == 5 else 5)]
    facts = work / "market.json"
    facts.write_text(json.dumps({**HOURS_OF_WEEKDAYS, "session_holidays": [20240209]}), encoding="utf-8")
    options = ["--input-tf", "1D", "--script-tf", "1W", "--syminfo", facts]
    six_bars(runner, module, options, opens, rows, work / "chart")


def stock_3_days(runner, module, work):
    """A stock's bars of three trading dates. No row stands on Monday, 15 January, so the bar of
    the 12th goes on until the 17th. Two bars stand before the range, with the price of the first."""
    bars = [(1, 2, 3), (4, 5, 8), (9, 10, 11), (12, 16, 17), (18, 19, 22), (23, 24, 25), (26, 29, 30),
            (31, 32, 33)]  # days of the year
    opens = [at_opening(days[0]) for days in bars[2:]]
    facts = work / "market.json"
    facts.write_text(json.dumps({**HOURS_OF_WEEKDAYS, "type": "stock"}), encoding="utf-8")
    # A day has one row, or its thirteen half hours.
    for input_tf, count in (("1D", 1), ("30", 13)):
        rows = [(at_opening(day) + k * 30 * MINUTE, price)
                for days, price in zip(bars, (PRICES[0], PRICES[0], *PRICES)) for day in days
                for k in range(count)]
        compare(runner, module, rows, ["--input-tf", input_tf, "--script-tf", "3D", "--syminfo", facts],
                [(opens[0], 1, 6), (opens[1], 3, 5)], at_opening(36),
                [(opens[2], PRICES[2], opens[4], PRICES[4], 1)], work / input_tf)


FORMS = {"other_zone": other_zone, "binary_chart": binary_chart, "long_warmup": long_warmup,
         "cut_end": cut_end, "listed_days": listed_days, "stock_3_days": stock_3_days}


def run(case, runner, module, planner, work):
    os.environ["PINEFORGE_REPLAY_RQ_PLANNER"] = str(planner)
    if case in FORMS:
        return FORMS[case](runner, module, work)
    if case in REQUESTS:
        period, enters, leaves = REQUESTS[case]
        rows = [(START + i * 15 * MINUTE, HOURS[i // 4]) for i in range(4 * len(HOURS))]
        options = ["--input-tf", 15, "--script-tf", 15, "--inputs", json.dumps({"period": period})]
        # The second range starts at 02:00, after 2 * 4 bars of warm-up.
        ranges = [(START, 0, 64), (START + 2 * HOUR, 8, 56)]
        expected = [(START + enters * HOUR, HOURS[enters], START + leaves * HOUR, HOURS[leaves], 1)]
        return compare(runner, module, rows, options, ranges, START + 16 * HOUR, expected, work / "chart")

    chart_tf, smaller_tf, length, opens = CHARTS[case]
    own = list(zip(opens, PRICES))
    smaller = [(stamp, price) for price, first, after in zip(PRICES, opens, opens[1:])
               for stamp in range(first, after, length)]
    for name, input_tf, rows in (("own", chart_tf, own), ("smaller", smaller_tf, smaller)):
        six_bars(runner, module, ["--input-tf", input_tf, "--script-tf", chart_tf], opens, rows, work / name)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
