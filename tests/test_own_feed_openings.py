# SPDX-License-Identifier: Apache-2.0
"""The exchange's own bars of a chart (own_feeds) can be shorter than their timeframe says.

A run never asks when they close. So it takes a week behind a day off, a month that begins on its first trading day, and
a day that opens in the morning behind one that opened in the evening. Bars of another timeframe are refused: they open
much sooner behind each other. pineforge-run and run_json.py say the same. The openings are made up.

usage: test_own_feed_openings.py <pineforge-run-test> <strategy library>
"""
from datetime import datetime
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from unittest.mock import patch

from test_open_quote import CLEAN, KEY, MINUTE, ROOT, pf_bars, refusal

HOUR = 60 * MINUTE
DAY = 24 * HOUR


def at(*texts):
    """Openings in 2025, each as month, day and time in UTC."""
    return [int(datetime.fromisoformat(f"2025-{text}+00:00").timestamp() * 1000) for text in texts]


def each(step, count):
    """So many openings, one step apart, from a Monday on."""
    return [at("01-06T10:00")[0] + k * step for k in range(count)]


# The timeframe that a file is named with, its openings, and how far apart its bars open if it is refused for that.
SCENES = {
    "weeks, two of them behind a day off": (
        "1W", at("01-06T10:00", "01-14T10:00", "01-20T10:00", "01-27T10:00", "02-04T10:00", "02-10T10:00"), None),
    "weeks over a change of the clocks": (
        "1W", at("03-03T15:00", "03-10T14:00", "03-17T14:00", "03-24T14:00", "03-31T14:00"), None),
    "months from their first trading day on": (
        "1M", at("01-02T10:00", "02-03T10:00", "03-03T10:00", "04-01T10:00", "05-01T10:00", "06-02T10:00"), None),
    "days that open in the evening, and one in the morning": (
        "1D", at("01-06T15:00", "01-07T15:00", "01-10T08:45", "01-10T15:00", "01-13T15:00", "01-14T15:00"), None),
    "bars of 240 minutes that a break cuts": (
        "240", [day + since for day in each(DAY, 4) for since in (0, 210 * MINUTE)], None),
    "three bars, too few to tell": ("1D", each(HOUR, 3), None),
    "four hours": ("1D", each(HOUR, 4), "1 hour"),
    "days": ("1W", [day for k, day in enumerate(each(DAY, 12)) if k % 7 < 5], "1 day"),
    "weeks": ("1M", each(7 * DAY, 8), "7 days"),
    "half hours": ("60", each(30 * MINUTE, 48), "30 minutes"),
    "months": ("2M", at(*(f"{month:02}-01T00:00" for month in range(1, 9))), "31 days"),
}


def file(openings):
    return "timestamp,open,high,low,close,volume\n" + "".join(f"{stamp},100,102,98,101,5\n" for stamp in openings)


def answer(program, module, work, tf, path):
    """How many of these bars a run has taken, or what it says that refuses them."""
    index = work / "index.json"
    index.write_text(json.dumps({"symbols": {}, "own_feeds": {tf: str(path)}}), encoding="utf-8")
    result = subprocess.run(list(map(str, [
        *program, "--so", module, "--ohlcv", work / "chart.csv", "--input-tf", "1", "--script-tf", "1",
        "--spill-dir", work, "--symbol-feeds", index])), capture_output=True, env=CLEAN)
    if result.returncode:
        assert result.returncode == 1, result
        return refusal(result.stdout)
    return json.loads(result.stdout)["applied_runtime"]["own_feeds"][tf]["bars"]


def run(runner, module, work):
    programs = {"pineforge-run": [runner], "run_json.py": [sys.executable, "-B", ROOT / "docker" / "run_json.py"]}
    path, binary, wrong = work / "own.csv", work / "own.bin", []
    (work / "chart.csv").write_text(file(each(MINUTE, 3)), encoding="utf-8")
    for name, (tf, openings, apart) in SCENES.items():
        path.write_text(file(openings), encoding="utf-8")
        with patch.object(pf_bars, "_feed_pair_error", lambda *rows: None):  # csv2bin asks when the bars close
            pf_bars.convert_csv(path, binary, symbol=KEY, tf=tf, feed=True)
        for program, command in programs.items():
            for source, front in (
                    (path, f"--symbol-feeds: {path}" if program == "pineforge-run"
                     else f"--symbol-feeds: feed own_feeds@{tf} ({path})"), (binary, f"binary bars: {binary}")):
                got = answer(command, module, work, tf, source)
                if got != (len(openings) if apart is None else (
                        f"{front}: its bars open {apart} apart, so they are not bars of {tf}. Give it the name of its "
                        "own timeframe", "symbol_feeds_refused", "feed_close_time_invalid")):
                    wrong.append(f"{name}, {source.suffix}, {program}: {got}")
    # Such a week doesn't hide that a later bar comes twice.
    _, openings, _ = SCENES["weeks, two of them behind a day off"]
    path.write_text(file([*openings, openings[-1]]), encoding="utf-8")
    for program, command in programs.items():
        got = answer(command, module, work, "1W", path)
        if got == len(openings) + 1 or not got[0].endswith("timestamps must increase") or got[1:] != (
                "symbol_feeds_refused", "feed_not_increasing"):
            wrong.append(f"a week that comes twice, {program}: {got}")
    assert not wrong, "\n".join(["", *wrong])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(*(Path(name).resolve() for name in sys.argv[1:]), Path(directory))
    print("PASS test_own_feed_openings")
