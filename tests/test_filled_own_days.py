# SPDX-License-Identifier: Apache-2.0
"""The exchange's own days of a chart (own_feeds) that look as in a file that a program has filled up.

ffill() in pandas gives a row to each day on which the market is closed, too: the bar in front once more, or one that is
flat at its close. The run would take these rows for trading days. So pineforge-run and run_json.py refuse such a file
in the same words. Without a volume and with no hours told it can be right as well, because an exchange that is open
every day writes such rows for days without a trade: the run goes on and warns. What the words tell a person to do
helps, and files with bars of their own are read as before. All prices, hours and days off are made up.

usage: test_filled_own_days.py <pineforge-run-test> <library of own_feeds_strategy>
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

HEADER, WARNING = "timestamp,open,high,low,close,volume\n", "filled_rows_on_days_off"
MONDAY, FIRST, DAY_OFF = date(2030, 1, 7), date(2030, 2, 11), date(2030, 2, 18)  # the chart begins with the second one
UTC, WEST, EAST = timezone.utc, ZoneInfo("America/New_York"), ZoneInfo("Asia/Tokyo")
# Where the file stamps a day: at the time and by the clock. In the west the clocks change on 10 March 2030.
OPENING, MIDNIGHT, DATE, CLOSE, EVENING = (time(9, 30), WEST), (time(), WEST), (time(), UTC), (time(16), WEST), (
    time(17), WEST)
HOURS = {"type": "stock", "timezone": "America/New_York", "session": "0930-1600"}
TOLD = {**HOURS, "session_holidays": [20300218]}
NIGHTS = {"type": "forex", "timezone": "America/New_York", "session": "1700-1700:23456"}


def own(count=75, closed=(5, 6)):
    """The days on which this market trades, of so many from Monday, 7 January 2030, on. Each has prices of its own."""
    days = (MONDAY + timedelta(days=k) for k in range(count))
    price = {day: 100 + day.toordinal() * 37 % 61 for day in days if day.weekday() not in closed and day != DAY_OFF}
    return {day: (open_, open_ + 3, open_ - 2, open_ + 1, 1000 + open_) for day, open_ in price.items()}


def filled(days, how="copied", volume=None, but=(), only=None):
    """The same days with a row for every other day between them. how: "copied" is the bar in front, "flat" its close,
    and "behind" the bar behind. volume: that of these rows, if not the bar's. but: days that stay out, and only: the
    ones that come in."""
    rows, day = {}, max(days) if how == "behind" else min(days)
    while min(days) <= day <= max(days):
        if day in days:
            *prices, traded = rows[day] = days[day]
        elif day not in but and (only is None or day in only):
            rows[day] = (*([prices[3]] * 4 if how == "flat" else prices), traded if volume is None else volume)
        day += timedelta(days=-1 if how == "behind" else 1)
    return rows


def weekends(*weeks):
    """The Saturdays and Sundays of these weeks of the file."""
    return [MONDAY + timedelta(days=7 * week + day) for week in weeks for day in (5, 6)]


def file(days, stamped=OPENING):
    """The price file. In the evening the row of a day is stamped on the day before."""
    clock, zone = stamped
    since = timedelta(days=clock == time(17))
    return HEADER + "".join(
        f"{int(datetime.combine(day - since, clock, zone).timestamp()) * 1000},{','.join(map(str, row))}\n"
        for day, row in sorted(days.items()))


def words(weeks, first, told=True):
    return (f"the file has a bar for every day of the calendar, and in {weeks} weeks the same two days only repeat the "
            f"bar in front of them, first bar {first}, as in a file that a program has filled up. From three of four "
            "weeks on the run refuses that, because it would take these rows for trading days. "
            + ("By its hours this market is closed then. " if told else "")
            + "Leave out the rows of days on which the market was closed"
            + ("" if told else '. If it trades every day, say `session`: "24x7" in its facts'))


SATURDAY = "6 (Saturday, 2030-01-12 14:30 UTC)"
SPECIAL = {date(2030, 2, 2): (90, 95, 88, 93, 700)}  # a Saturday on which this market trades
# The file, what the run is told of the market, and the words of the refusal.
REFUSED = {
    "copied, all told": (file(filled(own())), TOLD, words("10 of 10", SATURDAY)),
    "flat, all told": (file(filled(own(), "flat")), TOLD, words("10 of 10", SATURDAY)),
    "copied, no days off told": (file(filled(own())), HOURS, words("10 of 10", SATURDAY)),
    "flat, no days off told": (file(filled(own(), "flat")), HOURS, words("10 of 10", SATURDAY)),
    "copied, nothing told": (file(filled(own())), None, words("10 of 10", SATURDAY, False)),
    "flat, nothing told": (file(filled(own(), "flat")), None, words("10 of 10", SATURDAY, False)),
    "stamped at midnight": (
        file(filled(own()), MIDNIGHT), HOURS, words("10 of 10", "6 (Saturday, 2030-01-12 05:00 UTC)")),
    "stamped with the dates": (
        file(filled(own(), "flat"), DATE), None, words("10 of 10", "6 (Saturday, 2030-01-12 00:00 UTC)", False)),
    "stamped at the closes": (
        file(filled(own()), CLOSE), None, words("10 of 10", "6 (Saturday, 2030-01-12 21:00 UTC)", False)),
    "midnights in the east": (
        file(filled(own(), "flat"), (time(), EAST)), {"timezone": "Asia/Tokyo", "session": "0900-1500"},
        words("10 of 10", "6 (Friday, 2030-01-11 15:00 UTC)")),
    "nights": (file(filled(own()), EVENING), NIGHTS, words("10 of 10", "6 (Friday, 2030-01-11 22:00 UTC)")),
    "filled from behind": (
        file(filled(own(), "behind")), TOLD, words("10 of 10", "7 (Sunday, 2030-01-13 14:30 UTC)")),
    "a market that is closed on Fridays and Saturdays": (
        file(filled(own(closed=(4, 5)))), {**HOURS, "session": "0930-1600:12345"},
        words("9 of 10", "5 (Friday, 2030-01-11 14:30 UTC)")),
    "a Saturday that trades": (file(filled({**own(), **SPECIAL})), TOLD, words("9 of 10", SATURDAY)),
    "three weekends of four": (file(filled(own(29), only=weekends(0, 1, 2))), HOURS, words("3 of 4", SATURDAY)),
    "one week and a half": (file(filled(own(12))), HOURS, words("1 of 1", SATURDAY)),
    "four weeks, nothing told": (file(filled(own(29))), None, words("4 of 4", SATURDAY, False)),
    # The run leaves out a row without a volume only if hours are told and the row is stamped with its date.
    "the volume 0, all told": (file(filled(own(), volume=0)), TOLD, words("10 of 10", SATURDAY)),
    "no volume, hours told": (file(filled(own(), "flat", volume="")), HOURS, words("10 of 10", SATURDAY)),
}
TOKEN = filled(own(), "flat", volume=0)  # traded at an exchange that is open every day, but by nobody at weekends
THIN = filled({**own(), **{day: own(closed=())[day] for day in weekends(3, 7)}}, "flat", volume=0)
# The file, what the run is told, in how many weeks it is so, and how many rows there are. The run goes on and warns.
# expectation corrected: "the volume 0, nothing told" refused -> warned, because such a file can be right
WARNED = {
    "a share as a token": (file(TOKEN, DATE), None, "10 of 10", 21),
    "a thin coin that trades on two weekends": (file(THIN, DATE), None, "8 of 10", 17),
    "flat without a volume, stamped at the openings": (
        file(filled(own(), "flat", volume="")), None, "10 of 10", 21),
    "the volume 0, nothing told": (file(filled(own(), volume=0), DATE), None, "10 of 10", 21),
    "a time zone, but no hours": (
        file(filled(own(), volume=0), (time(), EAST)), {"timezone": "Asia/Tokyo"}, "10 of 10", 21),
}
STILL = dict.fromkeys(filled(own()), (100, 101, 99, 100, 5))  # every day like the one before
# At weekends the prices of the Friday once more, but each day has traded, and its volume is its own.
CALM = {day: row if day in own() else (*row[:4], 1 + day.toordinal() % 97) for day, row in filled(own()).items()}
IDLE = filled(own(closed=()), "flat", volume=0)
IDLE = {day: row if day.toordinal() % 4 else (*[IDLE[day - timedelta(days=1)][3]] * 4, 0)
        for day, row in IDLE.items() if day > MONDAY}  # no trade on every fourth day
# Files that the run takes as they are, without a word.
TAKEN = {
    "the exchange's own days": (file(own()), TOLD),
    "the same with nothing told": (file(own()), None),
    "a Saturday that trades": (file({**own(), **SPECIAL}), TOLD),
    "bars of every weekend, and hours that name none": (file(own(closed=())), HOURS),
    "bars of every day with nothing told": (file(own(closed=())), None),
    "a price that stands still, with nothing told": (file(STILL), None),
    "a coin that is calm at weekends": (file(CALM, DATE), None),
    "a thin coin without a trade on every fourth day": (file(IDLE, DATE), None),
    "one day off that somebody forgot": (file(filled(own(), only=[DAY_OFF])), HOURS),
    "one weekend in a long file": (file(filled(own(), only=weekends(0))), HOURS),
    "two weekends of four": (file(filled(own(29), only=weekends(0, 1))), HOURS),
    "Saturdays alone": (
        file(filled(own(), but=[day for day in weekends(*range(11)) if day.weekday() == 6])), HOURS),
    "three weeks, nothing told": (file(filled(own(22))), None),
    "the volume 0, stamped with the dates, hours told": (file(filled(own(), volume=0), DATE), HOURS),
    "no volume, stamped at midnight, hours told": (file(filled(own(), "flat", volume=""), MIDNIGHT), HOURS),
    "no volume, midnights by an offset": (
        file(filled(own(), "flat", volume=""), (time(), EAST)), {"timezone": "UTC+9", "session": "0900-1500"}),
    "told as a coin": (file(filled(own())), {"type": "crypto"}),
    "told that it trades every day": (file(filled(own())), {"session": "24x7"}),
    "a token, told that it trades every day": (file(TOKEN, DATE), {"session": "24x7"}),
    "nights from Sunday on": (file(own(), EVENING), NIGHTS),
}


def chart(every_hour=False):
    """Bars of an hour up to 22 March 2030, in the hours in which the market trades, or in all hours of every day."""
    days, zone, hours = (filled(own()), UTC, range(24)) if every_hour else (own(), WEST, range(9, 16))
    return HEADER + "".join(
        f"{int(datetime.combine(day, time(hour, 30 * (not every_hour)), zone).timestamp()) * 1000},50,52,49,51,7\n"
        for day in sorted(days) if day >= FIRST for hour in hours)


def answer(program, module, work, path, facts, bars="chart.csv"):
    """The days that the script has seen, each with its five values, what the report warns of such rows, and the lines
    on the screen that do. Or what the program says that refuses them, its code and its reason."""
    index, info = work / "index.json", work / "facts.json"
    index.write_text(json.dumps({"symbols": {}, "own_feeds": {"1D": str(path)}}), encoding="utf-8")
    info.write_text(json.dumps(facts), encoding="utf-8")
    result = subprocess.run(list(map(str, [
        *program, "--so", module, "--ohlcv", work / bars, "--input-tf", "60", "--script-tf", "60",
        "--spill-dir", work, "--outputs", "--symbol-feeds", index,
        *(("--syminfo", info) if facts else ())])), capture_output=True, env=CLEAN)
    if result.returncode:
        assert result.returncode == 1, result
        return refusal(result.stdout)
    report = json.loads(result.stdout)
    columns = [series["values"] for series in report["outputs"]["series"]]
    warned = [warning["args"] for warning in report["diagnostics"].get("warnings", ()) if warning["code"] == WARNING]
    lines = [line for line in result.stderr.decode().splitlines() if WARNING in line]
    return [row for row in zip(*columns) if row[0] is not None], warned, lines


def run(runner, module, work):
    programs = {"pineforge-run": [runner], "run_json.py": [sys.executable, "-B", ROOT / "docker" / "run_json.py"]}
    path, binary, wrong = work / "own.csv", work / "own.bin", []
    (work / "chart.csv").write_text(chart(), encoding="utf-8")
    (work / "every-hour.csv").write_text(chart(every_hour=True), encoding="utf-8")

    def refused(name, source, facts, why):
        for program, command in programs.items():
            front = (f"binary bars: {source}" if source == binary else f"--symbol-feeds: {source}"
                     if program == "pineforge-run" else f"--symbol-feeds: feed own_feeds@1D ({source})")
            got = answer(command, module, work, source, facts)
            if got != (f"{front}: {why}", "symbol_feeds_refused", "feed_close_time_invalid"):
                wrong.append(f"{name}, {source.suffix}, {program}: {got if isinstance(got[0], str) else 'taken'}")

    for name, (text, facts, why) in REFUSED.items():
        path.write_text(text, encoding="utf-8")
        refused(name, path, facts, why)
    path.write_text(REFUSED["copied, all told"][0], encoding="utf-8")
    with patch.object(pf_bars, "_feed_pair_error", lambda *rows: None):  # csv2bin asks when the bars close
        pf_bars.convert_csv(path, binary, symbol=KEY, tf="1D", feed=True)
    refused("a binary file", binary, TOLD, REFUSED["copied, all told"][2])
    for program, command in programs.items():
        for name, (text, facts, weeks, count) in WARNED.items():
            path.write_text(text, encoding="utf-8")
            hint = (f"In {weeks} weeks the same two days of the exchange's own daily bars only repeat the bar in front "
                    "of them, as in a file that a program has filled up. The run takes these rows for trading days. "
                    "Leave them out if the market was closed then. If it trades every day, say `session`: \"24x7\" in "
                    "its facts")
            got = answer(command, module, work, path, facts)
            if not got[0] or got[1:] != (
                    [{"count": count, "first_day": "2030-01-12", "hint": hint, "timeframe": "1D"}],
                    [f"warning: {WARNING}: {hint} (count: {count}, first_day: 2030-01-12, timeframe: 1D)"]):
                wrong.append(f"{name}, {program}: {got if isinstance(got[0], str) else got[1:]}")
        for name, (text, facts) in TAKEN.items():
            path.write_text(text, encoding="utf-8")
            got = answer(command, module, work, path, facts)
            if not got[0] or got[1:] != ([], []):
                wrong.append(f"{name}, {program}: {got}")
        # What the words tell a person to do: without these rows the script sees the exchange's own days. So it does
        # beside rows that the run leaves out by itself. And each day of a token is one, whether or not the run is told
        # that it trades every day. The script sees each of them once and in turn, so an average of them is right, too.
        for name, text, facts, bars, days in (
                ("without these rows", file(own()), TOLD, "chart.csv", own()),
                ("the same, stamped with the dates", file(own(), DATE), TOLD, "chart.csv", own()),
                ("copied, left out by the run", file(filled(own(), volume=0), DATE), TOLD, "chart.csv", own()),
                ("flat, left out by the run", file(filled(own(), "flat", volume=0), DATE), TOLD, "chart.csv", own()),
                ("a share as a token", file(TOKEN, DATE), None, "every-hour.csv", TOKEN),
                ("the same, told", file(TOKEN, DATE), {"session": "24x7"}, "every-hour.csv", TOKEN)):
            path.write_text(text, encoding="utf-8")
            got = answer(command, module, work, path, facts, bars)
            if got[0] != [row for day, row in sorted(days.items()) if day >= FIRST]:
                wrong.append(f"the days, {name}, {program}: {got}")
    assert not wrong, "\n".join(["", *wrong])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(*(Path(name).resolve() for name in sys.argv[1:]), Path(directory))
    print("PASS test_filled_own_days")
