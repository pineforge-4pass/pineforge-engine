# SPDX-License-Identifier: Apache-2.0
"""The warnings on days and their hours stand on the screen, too, the same in both programs."""
from datetime import datetime, timedelta
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from zoneinfo import ZoneInfo

ROOT = Path(__file__).resolve().parents[1]
RUN_JSON = ROOT / "docker" / "run_json.py"
NEW_YORK = ZoneInfo("America/New_York")
MONDAY = datetime(2024, 1, 8)
SHARE = {"timezone": "America/New_York", "session": "0930-1600", "mintick": 0.01}
HEADER = "timestamp,open,high,low,close,volume\n"


def weekdays(count, *clocks, but=()):
    """These times on each of the first weekdays from Monday, 8 January 2024, but for some of them."""
    days = [day for day in range(count * 7 // 5 + 7) if day % 7 < 5][:count]
    return [MONDAY + timedelta(days=day, hours=clock // 100, minutes=clock % 100)
            for day in days if day not in but for clock in clocks]


def milliseconds(stamp):
    return int(stamp.replace(tzinfo=NEW_YORK).timestamp() * 1000)


def both(runner, module, work, stamps, frames, info, status=0, fails=False, options=(), told=()):
    """The screen and the report of each program for a chart with these bars."""
    chart, facts = work / "chart.csv", work / "facts.json"
    chart.write_text(HEADER + "".join(f"{milliseconds(stamp)},10,11,9,10,1\n" for stamp in stamps), encoding="utf-8")
    facts.write_text(json.dumps(info), encoding="utf-8")
    env = {key: value for key, value in os.environ.items() if not key.startswith(("PINEFORGE_", "PF_", "TEST_"))}
    env.update(told)
    if fails:
        env["TEST_SCRIPT_ERROR"] = "1"  # the script stops itself on its last bar here
    answers = []
    for program in ([runner], [sys.executable, "-B", RUN_JSON]):
        result = subprocess.run(
            [*program, "--so", module, "--ohlcv", chart, "--input-tf", frames[0], "--script-tf", frames[1],
             "--spill-dir", work, "--syminfo", facts, *options], capture_output=True, env=env)
        assert result.returncode == status, (program, result.returncode, result.stdout[-2000:], result.stderr[-2000:])
        answers.append((result.stderr.decode(), result.stdout.decode()))
    return answers


def said(answers, code, words, facts):
    """Both screens have this one line on days, in the words that the report gives for it."""
    for screen, report in answers:
        found = [w["args"] for w in json.loads(report)["diagnostics"]["warnings"] if w["code"] == code]
        assert len(found) == 1 and words in found[0]["hint"], found
        lines = [line for line in screen.splitlines() if line.startswith("warning: ")]
        assert lines == [f"warning: {code}: {found[0]['hint']} ({facts})"], screen


def clock(stamp):
    """What the clock shows then, as a number: 1330 at half past one."""
    return stamp.hour * 100 + stamp.minute


def beside(runner, module, work, stamps, frames, info, ends):
    """The same with a script that reads another symbol without lookahead. At each of these ends a minute of that
    symbol closes, at the price that the clock shows then."""
    (work / "other.csv").write_text(HEADER + "".join(
        f"{milliseconds(end) - 60_000}" + f",{clock(end)}" * 4 + ",1\n" for end in ends), encoding="utf-8")
    index = work / "index.json"
    index.write_text(json.dumps({"symbols": {"TEST:S0": {
        "syminfo": {"timezone": "UTC", "session": "24x7"}, "feeds": {"1": "other.csv"}}}}), encoding="utf-8")
    return both(runner, module, work, stamps, frames, info, options=("--symbol-feeds", index),
                told={"TEST_OTHER_SYMBOLS": "1", "TEST_TRADE_STEP": "1"})


def silent(answers, seen):
    """No warning stands on the screen, and these are the prices of the other symbol that the script saw on the bars.
    It turns its position on every bar, to one unit more than the price, and two bars later that trade is closed."""
    for screen, report in answers:
        sizes = [trade["qty"] for trade in json.loads(report)["trades"] if not trade["open_at_end"]]
        assert ("warning" in screen, sizes) == (False, [price + 1 for price in seen]), (screen, sizes)


def close(runner, module, work):
    """A share's daily bars at 16:00. The same bars at 09:30 are right, and the screen is silent."""
    said(both(runner, module, work, weekdays(6, 1600), ("D", "D"), SHARE),
         "days_stamped_at_a_close", "stamp them at their openings", "session: 0930-1600")
    for screen, report in both(runner, module, work, weekdays(6, 930), ("D", "D"), SHARE):
        assert "warning" not in screen and "days_stamped" not in report, (screen, report[:2000])


def hours(runner, module, work):
    """A bar at the close and none at the opening: a file that stamps each bar at its end."""
    ends = [100 * hour + minute for hour in range(10, 16) for minute in (0, 30)] + [1600]
    said(both(runner, module, work, weekdays(3, *ends), ("30", "30"), SHARE),
         "bars_outside_named_hours", "stamp it at its opening", "session: 0930-1600")
    # A chart of days joined from bars, of which some lie outside, says how many.
    said(both(runner, module, work, weekdays(3, 830, 930, 1030), ("60", "D"), SHARE),
         "bars_outside_named_hours", "set session_kind to extended", "bars: 3, session: 0930-1600")
    # The other way round: a chart that is told as an extended one, and its file holds the regular hours alone.
    whole = {**SHARE, "session": "0400-2000", "session_kind": "extended", "regular_hours": "0930-1600"}
    regular = weekdays(20, *(100 * hour + 30 for hour in range(9, 16)))
    said(both(runner, module, work, regular, ("60", "60"), whole),
         "no_bars_outside_regular_hours", "or take a market profile that is for the regular hours alone",
         "days: 20, regular_hours: 0930-1600, session: 0400-2000")
    # One early bar is enough, and the screen is silent.
    for screen, report in both(runner, module, work, [MONDAY + timedelta(hours=8), *regular], ("60", "60"), whole):
        assert "warning" not in screen and "no_bars_outside" not in report, (screen, report[:2000])


def counted(runner, module, work):
    """Two days go on over a Wednesday without a bar. The bars are stamped with their dates."""
    said(both(runner, module, work, weekdays(10, 0, but=(2,)), ("D", "2D"), {**SHARE, "session": "1700-1700"}),
         "weekday_without_bars_counted", "name all days off in session_holidays, also those of the same year",
         "days: 1, first_day: 2024-01-10, requested_tf: 2D")
    # Where the hours don't count the days, such a date has a warning of its own if something hangs on it. Here the bars
    # begin on Tuesday, 2 January, and several days are counted from the first trading day of the year on.
    # expectation corrected: 2024-01-10 -> 2024-01-01, because the days made of bars are right around a Wednesday
    # without any, and the run no longer warns of it
    january = [stamp - timedelta(days=7) for stamp in weekdays(10, 930, 1030, but=(0,))]
    said(both(runner, module, work, january, ("60", "2D"), SHARE),
         "untold_days_without_bars", "name all days off in session_holidays", "days: 1, first_day: 2024-01-01")


def failed(runner, module, work):
    """A run that fails says only why, in its last line as before."""
    stamps = weekdays(8, 1600)
    said(both(runner, module, work, stamps, ("D", "D"), SHARE),
         "days_stamped_at_a_close", "stamp them at their openings", "session: 0930-1600")
    for screen, report in both(runner, module, work, stamps, ("D", "D"), SHARE, status=1, fails=True):
        last = json.loads(report.splitlines()[-1])
        assert (last["code"], "the script ends here" in last["error"]) == ("strategy_runtime_error", True), report
        assert "warning" not in screen, screen


def daily_bars(runner, module, work):
    """A share's daily bars don't show that its market closed early. Beside another symbol the run says so, until one
    day is named, here a made-up short Wednesday. On it the script then sees the other symbol's price of 13:00."""
    days, ends = weekdays(5, 930), weekdays(5, 1300, 1600)
    said(beside(runner, module, work, days, ("D", "D"), SHARE, ends),
         "other_symbol_beside_daily_bars", "Name all days off in session_holidays, also those of the same year ahead",
         "session: 0930-1600, symbol: TEST:S0")
    short = {**SHARE, "session_corrections": [[20240110, "0930-1300"]]}
    silent(beside(runner, module, work, days, ("D", "D"), short, ends), [1600, 1600, 1300])


def bar_ends(runner, module, work):
    """Bars that carry the time of their end. With each bar's own length taken off, the screen is silent and the script
    sees the other symbol's price at the bar's end. An hourly bar at 15:30 lasts half an hour."""
    halves = [100 * hour + minute for hour in range(10, 16) for minute in (0, 30)] + [1600]
    info = {**SHARE, "session_holidays": [20240115]}  # bars of four hours would ask for a day off or a short day
    for minutes, first, clocks in ((30, "10:00", halves), (60, "10:30", [*halves[1::2], 1600]),
                                   (240, "13:30", [1330, 1600])):
        frames, ends = (str(minutes), str(minutes)), weekdays(3, *clocks)
        said(beside(runner, module, work, ends, frames, info, ends),
             "bars_stamped_at_their_end", "take its own length off",
             f"first_time: {first}, minutes_late: {minutes}, session: 0930-1600")
        silent(beside(runner, module, work, weekdays(3, 930, *clocks[:-1]), frames, info, ends),
               [clock(end) for end in ends[:-2]])


def lists(runner, module, work):
    """Both programs name the same warnings, and the engine raises each of them, but for two of files beside the chart,
    which the programs raise."""
    names = []
    for path, start, end in ((RUN_JSON, "_DAY_WARNINGS = ", "))"),
                             (ROOT / "runner" / "batch_report.cpp", "void say_day_warnings", "continue;")):
        text = path.read_text(encoding="utf-8")
        names.append(sorted(re.findall(r'"([a-z_]{8,})"', text[text.index(start):].split(end)[0])))
    # expectation corrected: 5 -> 7, because two more warnings tell of a script that reads another symbol
    # expectation corrected: 7 -> 8, because one more tells of a file of days that another place's midnight cuts
    # expectation corrected: 8 -> 9, because one more tells of another symbol's days that are stamped late
    # expectation corrected: 9 -> 11, because the screen has the two warnings of the exchange's own bars as well
    # expectation corrected: 11 -> 12, because one more tells of another symbol's days that are stamped early
    # expectation corrected: 12 -> 13, because one more tells of a listed day off whose bars fill the usual hours
    # expectation corrected: 13 -> 14, because one more tells of a list of trading days that is too short in front
    # expectation corrected: 14 -> 15, because one more tells of a list of trading days that leaves one of them out
    # expectation corrected: 15 -> 16, because one more tells of an extended chart that has the regular hours alone
    # expectation corrected: 16 -> 18, because the screen has the two warnings of closes without a number as well
    # expectation corrected: 18 -> 19, because one more tells of days that stop ahead of the end of late trading
    # expectation corrected: 19 -> 20, because one more tells of a closing print in front of a day off
    # expectation corrected: 20 -> 21, because one more tells of an account that counts another currency 1 to 1
    # (docs/pages/report-schema.md, account_currency_rate_missing)
    # expectation corrected: 21 -> 20, because the engine no longer tells of days that stop ahead of the end of late
    # trading: that warning went with its rule
    # expectation corrected: 20 -> 21, because one more tells by which date a day counts whose night is written last
    # expectation corrected: 21 -> 22, because one more tells of bars that are stamped on another date than they open
    # expectation corrected: 22 -> 23, because one more tells of entries that the account can't pay
    # expectation corrected: 23 -> 24, because one more tells of entries that are smaller than the smallest quantity
    # expectation corrected: 24 -> 25, because one more tells of days without a bar at their end, on any chart
    # expectation corrected: 25 -> 26, because one more tells of days without a bar that nobody has named
    # expectation corrected: 26 -> 28, because the engine tells of a price step that nobody gave, and of one that is
    # expectation corrected: 28 -> 29, because one more tells of holidays with bars that count as days of their own
    # expectation corrected: 29 -> 30, because one more tells of a list of trading days that ends ahead of the data
    # expectation corrected: 30 -> 31, because one more tells of hours that are cut at midnight
    # (docs/pages/report-schema.md, session_cut_at_midnight)
    # expectation corrected: 31 -> 32, because one more names the dates for which the exchange's daily file has no bar
    # (docs/pages/report-schema.md, days_missing_in_daily_file)
    # expectation corrected: 32 -> 33, because one more tells of bars of several days and nobody has named a day off
    # (docs/pages/report-schema.md, days_off_not_named)
    # expectation corrected: 33 -> 34, because one more tells of rows that a program can have filled in
    # (docs/pages/report-schema.md, filled_rows_on_days_off): the programs see them, not the engine
    # expectation corrected: 34 -> 35, because one more tells of a file that version 2.0.2 refused
    # (docs/pages/report-schema.md, file_refused_before): that is known to the programs, too, and not to the engine
    assert names[0] == names[1] and len(names[0]) == 35, names
    engine = "".join(path.read_text(encoding="utf-8") for path in (ROOT / "src").rglob("*.[ch]pp"))
    assert [name for name in names[0] if f'"{name}"' not in engine] == [
        "file_refused_before", "filled_rows_on_days_off"]


def short_list(runner, module, work):
    """A chart of weeks with a list of all trading days that begins on its first Wednesday, and one with a list from a
    year before the bars on that leaves out its second Wednesday. The whole list is enough, and the screen is silent."""
    days = weekdays(10, 930)
    before = [MONDAY + timedelta(days=day, hours=9, minutes=30) for day in range(-364, 0) if day % 7 < 5]

    def listed(opens):
        named = {"symbol_calendar_days": len(opens)}
        for place, day in enumerate(opens):
            named[f"symbol_calendar_open:{place}"] = milliseconds(day)
            named[f"symbol_calendar_close:{place}"] = milliseconds(day.replace(hour=16, minute=0))
        return {**SHARE, "syminfo_metadata": named}

    said(both(runner, module, work, days, ("D", "W"), listed(days[2:])),
         "listed_days_begin_late", "Begin the list a year before the first bar",
         "first_bar: 2024-01-08, first_day: 2024-01-10")
    lacking = [day for day in [*before, *days] if day != days[7]]
    said(both(runner, module, work, days, ("D", "W"), listed(lacking)),
         "bars_on_unlisted_day", "If the market was shut, take these rows out of the file.",
         "days: 1, first_day: 2024-01-17")
    for screen, report in both(runner, module, work, days, ("D", "W"), listed([*before, *days])):
        assert "warning" not in screen and "listed_day" not in report, (screen, report[:2000])


def closes(runner, module, work):
    """No day is wrong here, but two closes of one entry without a number of their own are one close. The script
    closes a half of it twice, by default in one calculation, with "ANY" on two bars. Only one of the two trades."""
    days = weekdays(6, 930)
    for rule, code, words, facts in (
            ("FIFO", "closes_count_as_one", "Send one close for all that is wanted.",
             f"entry: A, time_ms: {milliseconds(days[2])}"),
            ("ANY", "entry_served_by_earlier_close", "closes nothing of it",
             f"entry: A, time_ms: {milliseconds(days[3])}")):
        said(both(runner, module, work, days, ("D", "D"), SHARE, told={"TEST_CLOSES_WITHOUT_NUMBER": rule}),
             code, words, facts)


def money(runner, module, work):
    """An account of 1,000,000 and two entries of 150,000.05 shares at 10, on the second bar and on the sixth. An order
    has whole shares. Both are refused, and one line says so, with the money that the first one needed and the money
    that was there."""
    days = weekdays(6, 930)
    said(both(runner, module, work, days, ("D", "D"), SHARE, told={"TEST_ENTRY_UNITS": "150000.05"}),
         "entries_not_paid_for", "use a smaller size, more initial_capital",
         f"available: 1000000, entries: 2, needed: 1500000, of_entries: 2, time_ms: {milliseconds(days[1])}")
    # Entries of 600,000 on every second bar, and none is closed: the account takes the first one. Two of three are
    # refused, so the screen says it. On two days less it is one of two, which many a script means so: there the
    # report alone has it.
    more, told = ("--overrides", '{"pyramiding":"3"}'), {"TEST_ENTRY_UNITS": "60000", "TEST_TRADE_STEP": "2"}
    said(both(runner, module, work, days, ("D", "D"), SHARE, options=more, told=told),
         "entries_not_paid_for", "use a smaller size, more initial_capital",
         f"available: 400000, entries: 2, needed: 600000, of_entries: 3, time_ms: {milliseconds(days[3])}")
    for screen, report in both(runner, module, work, days[:4], ("D", "D"), SHARE, options=more, told=told):
        found, = (w["args"] for w in json.loads(report)["diagnostics"]["warnings"]
                  if w["code"] == "entries_not_paid_for")
        assert (found["entries"], found["of_entries"], "warning" in screen) == (1, 2, False), (found, screen)


def without_bar(runner, module, work):
    """A future that traded up to noon on a Wednesday off. The exchange's bar that is stamped on the evening in front of
    it holds the Thursday, too, or the file has lost this one: nothing shows that for certain. So the run names both
    dates, and both screens have them all as the file with the facts takes them. With a day off of the user's own, and
    with an empty list, which says that there is none, the screen is silent, and nothing but the warning has gone."""
    future = {"timezone": "America/New_York", "session": "1800-1700", "type": "futures", "mintick": 0.01}
    evening = MONDAY - timedelta(hours=6)
    stamps = [evening + timedelta(days=day, hours=hour) for day in range(5) for hour in range(18 if day == 2 else 23)]
    (work / "days.csv").write_text(HEADER + "".join(
        f"{milliseconds(evening + timedelta(days=day))},10,11,9,10,{volume}\n"
        for day, volume in ((0, 23), (1, 23), (2, 41), (4, 23))), encoding="utf-8")
    index = work / "index.json"
    index.write_text(json.dumps({"symbols": {}, "own_feeds": {"1D": "days.csv"}}), encoding="utf-8")
    answers = both(runner, module, work, stamps, ("60", "60"), future, options=("--symbol-feeds", index))
    said(answers, "days_missing_in_daily_file",
         "has one bar too few for each of these: 2024-01-10 or 2024-01-11, although the market traded",
         'dates: 2024-01-10 or 2024-01-11, days: 1, "dates_in_doubt": [20240110,20240111]')
    for days_off in ([], [20240110]):
        told = both(runner, module, work, stamps, ("60", "60"), {**future, "session_holidays": days_off},
                    options=("--symbol-feeds", index))
        for (screen, report), (_, named) in zip(told, answers):
            assert "warning" not in screen and "_daily_file" not in report, (screen, report[:2000])
            if not days_off:
                assert json.loads(report)["trades"] == json.loads(named)["trades"], (report[:2000], named[:2000])


if __name__ == "__main__":
    case, program, library = sys.argv[1], *map(Path, sys.argv[2:])
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        {"close": close, "hours": hours, "counted": counted, "failed": failed, "lists": lists,
         "daily_bars": daily_bars, "bar_ends": bar_ends, "short_list": short_list, "closes": closes,
         "money": money, "without_bar": without_bar}[case](program, library, Path(directory))
