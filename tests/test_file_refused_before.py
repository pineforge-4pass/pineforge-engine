# SPDX-License-Identifier: Apache-2.0
"""A file of the exchange's own bars (own_feeds) that version 2.0.2 refused and that a run reads today says so.

2.0.2 refused each file in which a bar closes behind the opening of the next one, and a bar without a `time_close`
counts as long as its timeframe. Most of these files are right, such as weeks behind a day off. But one that is cut or
dated by another clock, or stamped where its bars end, looks the same, and a request can show one of its bars too early
or too late. So pineforge-run and run_json.py say it once for each such file, in the same words, and nothing else moves.
What the words tell a person to do helps. All prices, hours and days off are made up.

usage: test_file_refused_before.py <pineforge-run-test> <library of own_feeds_strategy>
"""
from datetime import date, datetime, time, timedelta, timezone
import json
from pathlib import Path
import subprocess
import sys
import tempfile
from unittest.mock import patch
from zoneinfo import ZoneInfo

from test_open_quote import CLEAN, KEY, ROOT, pf_bars, refusal

CODE, UTC, EAST = "file_refused_before", timezone.utc, ZoneInfo("Asia/Tokyo")
OFF = (date(2030, 2, 15), date(2030, 3, 4))  # a Friday and a Monday
FACTS = {"type": "stock", "timezone": "Asia/Tokyo", "session": "1000-1600", "session_holidays": [20300215, 20300304]}
# The days on which this market trades, from Wednesday, 2 January, to Friday, 28 June 2030.
DAYS = [day for day in (date(2030, 1, 2) + timedelta(days=k) for k in range(178))
        if day.weekday() < 5 and day not in OFF]
SHORT = date(2030, 3, 28)  # a Thursday that ends at 13:00
# A market that opens on Sunday evening, and the dates on which it trades from Monday, 7 January, on.
EVENINGS = {"type": "futures", "timezone": "America/Chicago", "session": "1700-1600:23456"}
DATES = [day for day in (date(2030, 1, 7) + timedelta(days=k) for k in range(75)) if day.weekday() != 5]
# A market whose day begins with the night in front of it. Behind a day off it begins in the morning.
NIGHTS = {**FACTS, "session": "1700-0500,0930-1500:23456"}


def groups(key, days=DAYS):
    """The days of each bar of a file: those of a week, of a month, or one day."""
    found = {}
    for day in days:
        found.setdefault(key(day), []).append(day)
    return list(found.values())


WEEKS, MONTHS, EACH = groups(lambda day: day.isocalendar()[:2]), groups(lambda day: day.month), groups(date.toordinal)


def at(day, clock, zone=EAST):
    return int(datetime.combine(day, clock, zone).timestamp()) * 1000


def opening(days):
    return at(days[0], time(10))


def close(days):
    return at(days[-1], time(16))


def first_trade(days):
    before = days[0] - timedelta(days=3 if days[0].weekday() == 0 else 1)
    return at(before, time(17)) if before in DAYS else at(days[0], time(9, 30))


def values(days, more=0):
    """The bar of these days: the first opening, the highest and the lowest price, the last close and the volume of all,
    and `more`."""
    first, last = (100 + day.toordinal() * 37 % 61 for day in (days[0], days[-1]))
    middle = [100 + day.toordinal() * 37 % 61 for day in days]
    return first, max(middle) + 3, min(middle) - 2, last + 1, more + sum(1000 + price for price in middle)


def file(bars, stamp=opening, closed=None, more=5):
    """A price file with the days of each of its bars, the stamp of each, and the time at which it closes if there is
    one. The exchange has a larger volume than the chart, so a value tells where it comes from."""
    rows = [[stamp(days), *values(days, more), *([closed(days)] if closed else [])] for days in bars]
    names = "timestamp,open,high,low,close,volume" + (",time_close" if closed else "")
    return "\n".join([names, *(",".join(map(str, row)) for row in rows)]) + "\n"


def words(bar, opened, later):
    refused = f"Version 2.0.2 refused this file, because bar {bar} ({opened} UTC)"
    if later is None:
        return (f"{refused} doesn't close behind its own opening. The run reads it now and doesn't go by the times at "
                "which the bars of this file close. Put the right ones into the column time_close, or take that column "
                "out")
    return (f"{refused} closes behind the opening of the next one ({later} UTC). The run reads it now. If its bars are "
            "cut or dated by another clock than the market's, or stamped where they end, a request can show one a bar "
            "too early or too late: compare a few of them with the chart, and stamp each bar at its opening, a week or "
            "a month at that of its first trading day. If they are right, a column time_close with the time at which "
            "each of them closes ends this warning")


def warning(tf, bar, opened, later=None):
    """What the report says, and the line on the screen. opened and later: when that bar opens, and the next one."""
    stamp = lambda text: int(datetime.fromisoformat(text + "+00:00").timestamp()) * 1000
    told = {"bar": bar, "hint": words(bar, opened, later), **({"next_ms": stamp(later)} if later else {}),
            "time_ms": stamp(opened), "timeframe": tf}
    facts = ", ".join(f"{name}: {value}" for name, value in told.items() if name != "hint")
    return told, f"warning: {CODE}: {told['hint']} ({facts})"


# The timeframe of a file, its text, and the first bar that 2.0.2 names, if it refused the file: its number and opening,
# and the opening of the next one. A scene with facts of its own has its days as the chart, too.
SCENES = {
    "weeks stamped at their closes, a Friday off": (
        "1W", file(WEEKS, close), (6, "2030-02-08 07:00", "2030-02-14 07:00")),
    "weeks from their first trading day on, a Monday off": (
        "1W", file(WEEKS[1:]), (9, "2030-03-05 01:00", "2030-03-11 01:00")),
    "months from their first trading day on": (
        "1M", file(MONTHS), (1, "2030-01-02 01:00", "2030-02-01 01:00")),
    "days stamped at their closes, one of them a short day": (
        "1D", file(EACH, lambda days: at(days[0], time(13)) if days[0] == SHORT else close(days)),
        (DAYS.index(SHORT), "2030-03-27 07:00", "2030-03-28 04:00")),
    "days cut at midnight, and on a Sunday the clock goes forward": (
        "1D", file(groups(date.toordinal, DATES), lambda days: at(days[0], time(), ZoneInfo("America/Chicago"))),
        (54, "2030-03-10 06:00", "2030-03-11 05:00"), EVENINGS),
    "days that begin in the evening, and one that has no night": (
        "1D", file(EACH, first_trade), (1, "2030-01-02 00:30", "2030-01-02 08:00"), NIGHTS),
    "a third bar that closes at its opening": (
        "1D", file(EACH, closed=lambda days: (opening if days[0] == DAYS[2] else close)(days)),
        (3, "2030-01-04 01:00", None)),
    "a last bar that closes ahead of its opening": (
        "1D", file(EACH, closed=lambda days: opening(days) - 1 if days[0] == DAYS[-1] else close(days)),
        (len(DAYS), "2030-06-28 01:00", None)),
    "weeks behind a day off with their closes": ("1W", file(WEEKS[1:], closed=close), None),
    "months with their closes": ("1M", file(MONTHS, closed=close), None),
    "weeks without a day off": ("1W", file(WEEKS[10:]), None),
    "days at their openings": ("1D", file(EACH), None),
}


def answer(program, module, work, files, period, facts=None, chart="chart.csv"):
    """The five values that the script gets, each time with the day of the chart on which it gets them, what the report
    warns of such files, and the lines on the screen that do."""
    index, info = work / "index.json", work / "facts.json"
    index.write_text(json.dumps({"symbols": {}, "own_feeds": {tf: str(path) for tf, path in files.items()}}),
                     encoding="utf-8")
    info.write_text(json.dumps(facts or FACTS), encoding="utf-8")
    result = subprocess.run(list(map(str, [
        *program, "--so", module, "--ohlcv", work / chart, "--input-tf", "D", "--script-tf", "D",
        "--spill-dir", work, "--outputs", "--inputs", json.dumps({"period": period}), "--symbol-feeds", index,
        "--syminfo", info])), capture_output=True, env=CLEAN)
    if result.returncode:
        assert result.returncode == 1, result
        return refusal(result.stdout)
    report = json.loads(result.stdout)
    rows = zip(DAYS, *(series["values"] for series in report["outputs"]["series"]))
    told = [one["args"] for one in report["diagnostics"].get("warnings", ()) if one["code"] == CODE]
    return ([row for row in rows if row[1] is not None], told,
            [line for line in result.stderr.decode().splitlines() if CODE in line])


def run(runner, module, work):
    programs = {"pineforge-run": [runner], "run_json.py": [sys.executable, "-B", ROOT / "docker" / "run_json.py"]}
    path, binary, more, wrong = work / "own.csv", work / "own.bin", work / "more.csv", []
    (work / "chart.csv").write_text(file(EACH, more=0), encoding="utf-8")

    def judged(name, program, got, *expected):
        """These warnings and no other."""
        if len(got) != 3 or not isinstance(got[0], list) or got[1:] != (
                [told for told, _ in expected], [line for _, line in expected]):
            wrong.append(f"{name}, {program}: {got if not isinstance(got[0], list) else got[1:]}")

    for name, (tf, text, misfit, *own) in SCENES.items():
        path.write_text(text, encoding="utf-8")
        sources, chart = [path], (*own, path) if own else ()
        if misfit is None or misfit[0] < len(DAYS):  # csv2bin takes no such last bar
            with patch.object(pf_bars, "_feed_pair_error", lambda *rows: None):  # it asks when the bars close
                pf_bars.convert_csv(path, binary, symbol=KEY, tf=tf, feed=True)
            sources.append(binary)
        for program, command in programs.items():
            for source in sources:
                judged(f"{name}, {source.suffix}", program, answer(command, module, work, {tf: source}, tf, *chart),
                       *([warning(tf, *misfit)] if misfit else []))

    # Each such file has a warning of its own.
    weeks, months = (SCENES[f"{unit} from their first trading day on" + rest]
                     for unit, rest in (("weeks", ", a Monday off"), ("months", "")))
    path.write_text(weeks[1], encoding="utf-8")
    more.write_text(months[1], encoding="utf-8")
    for program, command in programs.items():
        judged("weeks and months", program, answer(command, module, work, {"1W": path, "1M": more}, "1W"),
               warning("1W", *weeks[2]), warning("1M", *months[2]))

    # What the words tell a person to do: weeks that are stamped at the openings of their first trading days show each
    # one on its last day, and nothing is said. Closes end the warning, and no value changes.
    path.write_text(file(WEEKS[1:9]), encoding="utf-8")
    for program, command in programs.items():
        got = answer(command, module, work, {"1W": path}, "1W")
        judged("weeks stamped at their openings", program, got)
        seen = [row for row in got[0] if WEEKS[1][0] <= row[0] <= WEEKS[8][-1]]
        if seen != [(week[-1], *values(week, 5)) for week in WEEKS[1:9]]:
            wrong.append(f"weeks stamped at their openings, {program}: {seen}")
        shown = []
        for name in ("months from their first trading day on", "months with their closes"):
            more.write_text(SCENES[name][1], encoding="utf-8")
            shown.append(answer(command, module, work, {"1M": more}, "1M")[0])
        whole = [row for row in shown[0] if row[0] > MONTHS[0][-1]]  # the chart's data can begin inside the first one
        if shown[0] != shown[1] or whole != [(month[-1], *values(month, 5)) for month in MONTHS[1:]]:
            wrong.append(f"months with and without their closes, {program}: {shown}")
    assert not wrong, "\n".join(["", *wrong])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(*(Path(name).resolve() for name in sys.argv[1:]), Path(directory))
    print("PASS test_file_refused_before")
