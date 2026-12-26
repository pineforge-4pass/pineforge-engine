# SPDX-License-Identifier: Apache-2.0
"""A market profile gives the facts of a symbol's market, and the user's own values go before it, name by name
(docs/pages/configuration.md, "The facts of a market").

  python3 tests/test_market_profiles.py CASE PINEFORGE-RUN PINEFORGE-LIVE LIBRARY

CASE is history, together, dates, live, ledger, closing, names, plan, sisters or shipped.
"""
from datetime import date, datetime, timedelta
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import sqlite3
import subprocess
import sys
import tempfile
from zoneinfo import ZoneInfo

from native_live_report_e2e import write_csv

DOCKER = Path(__file__).resolve().parents[1] / "docker"
FOLDER = Path("share/pineforge/market-profiles")
HOUR = 3_600_000
# 7 January 2030, 09:00 in a zone that lies five hours behind UTC. 1 January 2030 is a Tuesday.
MONDAY = 1_893_456_000_000 + (6 * 24 + 14) * HOUR

# A made-up market with six hours a day. Its price step is 0.01, and 0.05 from a price of 10 on.
HEAD = {"name": "Made-up shares", "checked": "2030-01-05", "days_off_until": "2030-03-29",
        "source": "made up for this test"}
FACTS = {"type": "stock", "timezone": "Etc/GMT+5", "session": "0900-1500", "extended_hours": "0700-1800",
         "mintick": 0.01, "variable_tick_size": "0.01 10 0.05", "currency": "EUR",
         "session_holidays": [20300101, 20300115], "session_corrections": [[20300110, "0900-1200"]]}
# The profile of the futures has no days off. Round the clock there are none.
PROFILES = {"made-up-futures": {"profile": {"name": "Made-up futures", "checked": "2030-01-04", "days_off_until": None},
                                "syminfo": {"type": "futures", "timezone": "Etc/GMT+5", "session": "0900-1500",
                                            "mintick": 0.25, "pricescale": 4, "minmove": 1, "qty_step": 1}},
            "made-up-shares": {"profile": HEAD, "syminfo": FACTS},
            "round-the-clock": {"profile": {"name": "Made-up coins", "checked": "2030-01-06"},
                                "syminfo": {"type": "crypto", "timezone": "UTC", "session": "24x7"}}}
# expectation corrected: "each weekday counts as a trading day" -> these words, because that holds for a live run alone.
# Over history the bars show the days off on most markets (docs/pages/configuration.md, "The facts of a market").
# expectation corrected: "the bars show the days" -> "but not those with some hours of trading", because on such a
# holiday a futures market has bars, and the run took them for a trading day
# expectation corrected: "all days off", here and in the two texts below -> also those ahead of the data, because the
# first week, the first month and a count of days begin with them, and no bar shows them (docs/pages/report-schema.md)
NO_DAYS_OFF = ("warning: the market profile made-up-futures has no days off in it. A live run counts each weekday as a "
               "trading day then; over history the bars of most markets show the days off, but not those with some "
               "hours of trading. Name all days off in session_holidays, also those of the same year ahead of your "
               "first bar, such as 1 January.")
ZONE_ALONE = ("--market-profile: made-up-shares: your timezone Etc/GMT+4 isn't the profile's Etc/GMT+5; say the "
              "session, too, or leave the timezone out")
# The same facts as the strategy finds them.
REACHED = {**{name: FACTS[name] for name in ("type", "timezone", "session", "extended_hours", "mintick", "currency",
                                             "session_holidays")},
           "price_steps": [0.01, 0.05], "price_limits": [10], "session_corrections": ["20300110 0900-1200"]}
# Up to which day the profile's days off go, where these count: up to there the engine warns of no day without a bar
# (docs/pages/report-schema.md, untold_days_without_bars).
UNTIL, NO_END = {"number days_off_until": 20300329}, {"number days_off_until": None}


def installed(program, work):
    """The program in an installation of its own that has the made-up profiles. It looks for them from its own
    place, <prefix>/bin."""
    prefix = work / program.stem
    (prefix / FOLDER).mkdir(parents=True)
    for name, profile in PROFILES.items():
        (prefix / FOLDER / f"{name}.json").write_text(json.dumps(profile, indent=2))
    (prefix / "bin").mkdir()
    # run_json.py imports the files beside it.
    for file in program.parent.iterdir() if program.suffix == ".py" else (program,):
        if not file.is_file():
            continue
        try:
            os.link(file, prefix / "bin" / file.name)
        except OSError:  # another file system
            shutil.copy2(file, prefix / "bin" / file.name)
    return prefix / "bin" / program.name


def run(command, facts=None, code=0):
    """What the program says, and the facts that have reached the strategy."""
    environment = {key: value for key, value in os.environ.items() if not key.startswith(("PINEFORGE_", "PF_"))}
    if facts is not None:
        facts.unlink(missing_ok=True)
        environment.update(PINEFORGE_TEST_FACTS=str(facts),
                           PINEFORGE_TEST_NAMES="closing_prints,sector,pro_name,root,pricescale,minmove,days_off_until")
    result = subprocess.run(list(map(str, command)), capture_output=True, text=True, env=environment)
    assert result.returncode == code, (command, result.returncode, result.stdout[-2000:], result.stderr[-2000:])
    return result, json.loads(facts.read_text()) if facts is not None and facts.exists() else None


def bars(*days, hours=range(6)):
    """Six bars of an hour on each of these days, counted from that Monday. `hours` counts others from 09:00."""
    return [dict(ts_open=MONDAY + (24 * day + hour) * HOUR, o=100, h=101, l=99, c=100, v=1)
            for day in days for hour in hours]


def held(facts, expected, what):
    got = {name: facts[name] for name in expected}
    assert got == expected, (what, "expected", expected, "got", got)


def told(set_over_it=(), days_off="profile", of_profile=(20300110,), days_set_over_it=()):
    """What a report says of the profile: its own head, its sum, and what the user has set over it."""
    text = json.dumps(PROFILES["made-up-shares"], indent=2)
    # expectation corrected: eight parts -> nine, because the report says of each date with hours of its own from whom
    # it is (docs/pages/report-schema.md).
    return {"name": "made-up-shares", "words": HEAD["name"], "checked": HEAD["checked"],
            "days_off_until": HEAD["days_off_until"], "source": HEAD["source"],
            "sha256": hashlib.sha256(text.encode()).hexdigest(), "set_over_it": list(set_over_it), "days_off": days_off,
            "session_corrections": {"profile": list(of_profile), "own": [], "set_over_it": list(days_set_over_it)}}


def backtests(runner, library, work):
    """The two programs that play history, as one call."""
    chart = work / "chart.csv"
    programs = [[installed(runner, work)], [sys.executable, "-B", installed(DOCKER / "run_json.py", work)]]

    def play(*options, days=(0,), code=0):
        """The report, the screen and the facts, once for each program."""
        write_csv(chart, bars(*days))
        answers = []
        for number, program in enumerate(programs):
            result, facts = run([*program, "--so", library, "--ohlcv", chart, "--input-tf", "60", "--script-tf", "60",
                                 "--spill-dir", work, *options], work / f"facts-{number}.json", code)
            answers.append((json.loads(result.stdout), result.stderr, facts))
        return answers

    return play


def history(runner, _live, library, work):
    play, own = backtests(runner, library, work), work / "own.json"

    # Nothing chosen: the report has no word of a profile, and the engine's own values count.
    for report, screen, facts in play():
        assert "market_profile" not in report["applied_runtime"] and "made-up" not in screen, (report, screen)
        held(facts, {"type": "crypto", "session": "24x7", "mintick": 0.01, "session_holidays": []}, "nothing chosen")

    # The profile alone.
    answers = play("--market-profile", "made-up-shares")
    for report, _, facts in answers:
        held(facts, {**REACHED, **UNTIL}, "the profile alone")
        assert report["applied_runtime"]["market_profile"] == told(), report["applied_runtime"]
        assert "notes" not in report["diagnostics"], report["diagnostics"]
    assert answers[0][0]["applied_runtime"] == answers[1][0]["applied_runtime"], answers

    # A price step of the user's own takes the place of the step and of the table by price. The user's list of days
    # off takes the place of the profile's, and the 10th leaves the profile's days with hours of their own.
    own.write_text(json.dumps({"mintick": 0.25, "session_holidays": [20300110], "sector": "water"}))
    answers = play("--market-profile", "made-up-shares", "--syminfo", own)
    for report, _, facts in answers:
        held(facts, {**REACHED, **NO_END, "mintick": 0.25, "price_steps": [], "price_limits": [], "text sector": "water",
                     "session_holidays": [20300110], "session_corrections": []}, "beside a file")
        assert report["applied_runtime"]["market_profile"] == told(
            ("mintick", "variable_tick_size", "session_holidays", "session_corrections"), "own",
            of_profile=(), days_set_over_it=(20300110,)), report
    assert answers[0][0]["applied_runtime"] == answers[1][0]["applied_runtime"], answers

    # The chart goes on to 1 April, a Monday, and the profile's days off end with 29 March.
    end = ("the days off of the market profile made-up-shares end with 2030-03-29, and the last bar is of 2030-04-01. "
           "Behind that day each weekday counts as a trading day. Give a whole list of your own in session_holidays, "
           "also with the days off of the same year ahead of your first bar, such as 1 January.")
    for report, screen, _ in play("--market-profile", "made-up-shares", days=(0, 84)):
        assert report["diagnostics"]["notes"] == [end] and screen.count(f"warning: {end}\n") == 1, (report, screen)
    for report, screen, _ in play("--market-profile", "made-up-shares", "--syminfo", own, days=(0, 84)):
        assert "notes" not in report["diagnostics"] and end not in screen, "the user's list has no such end"

    # A profile without days off: the report and the screen say what to do. They are silent where the user has named
    # days off, and for a market that trades round the clock.
    for report, screen, _ in play("--market-profile", "made-up-futures"):
        assert report["applied_runtime"]["market_profile"]["days_off"] == "none", report["applied_runtime"]
        assert screen.count(NO_DAYS_OFF + "\n") == 1, screen
        assert report["diagnostics"]["notes"] == [NO_DAYS_OFF.replace("warning: ", "")], report["diagnostics"]
    for options in (("made-up-futures", "--syminfo", own), ("round-the-clock",)):
        for report, screen, _ in play("--market-profile", *options):
            assert "notes" not in report["diagnostics"] and "warning: the market" not in screen, (options, screen)

    # A name that isn't there.
    for report, _, facts in play("--market-profile", "made-up-share", code=2):
        assert report["code"] == "run_request_invalid" and facts is None, (report, facts)
        assert report["error"] == ('--market-profile: there is no market profile "made-up-share"; there are '
                                   "made-up-futures, made-up-shares, round-the-clock"), report


def together(runner, _live, library, work):
    """Some names state one fact together. Where the user says it, nothing of the profile's stays beside it."""
    play, own = backtests(runner, library, work), work / "own.json"
    listed = {"symbol_calendar_days": 1, "symbol_calendar_open:0": MONDAY, "symbol_calendar_close:0": MONDAY + 6 * HOUR}
    for profile, record, days_off, reached in (
            # The days with hours of their own go by the usual hours, and all hours by the time zone.
            ("made-up-shares", {"session": "0900-1600"}, "profile",
             {**REACHED, "session": "0900-1600", "session_corrections": []}),
            ("made-up-shares", {"timezone": "Etc/GMT+4", "session": "0900-1700"}, "profile",
             {**REACHED, "timezone": "Etc/GMT+4", "session": "0900-1700", "extended_hours": "",
              "session_corrections": []}),
            # The profile's own words are no other hours. Those that name no days mean Monday to Friday.
            ("made-up-shares", {"timezone": "Etc/GMT+5", "session": "0900-1500:23456"}, "profile",
             {**REACHED, "session": "0900-1500:23456"}),
            # Round the clock the hours are the same in every zone.
            ("round-the-clock", {"timezone": "Etc/UTC"}, "none", {"timezone": "Etc/UTC", "session": "24x7"}),
            # The list of all trading days has the days off and the short ones in it. The table of numbers counts, too.
            ("made-up-shares", {"syminfo_metadata": listed}, "own",
             {**REACHED, "session_holidays": [], "session_corrections": []}),
            # The price step is a number, two counts or a table by price. One count alone stands beside the profile's
            # number.
            # expectation corrected: 0.01 -> 0.05, because a script reads the step of the two counts: TradingView's
            # manual, "Chart information", has syminfo.mintick = syminfo.minmove / syminfo.pricescale. 0.01 is the
            # engine's own number, for a symbol without a step.
            ("made-up-futures", {"syminfo_metadata": {"pricescale": 100, "minmove": 5}}, "none",
             {"mintick": 0.05, "number pricescale": 100, "number minmove": 5}),
            ("made-up-futures", {"pricescale": 100}, "none",
             {"mintick": 0.25, "number pricescale": 100, "number minmove": None}),
            ("made-up-futures", {"variable_tick_size": "0.25 10 0.5"}, "none",
             {"mintick": 0.25, "price_steps": [0.25, 0.5], "number pricescale": None, "number minmove": None}),
            # The least quantity is its step, too.
            ("made-up-futures", {"mincontract": 5}, "none", {"qty_step": 5}),
            # An empty list says that there are no days off. A short day names none, but for the word DAYOFF.
            ("made-up-futures", {"session_holidays": []}, "own", {"session_holidays": []}),
            ("made-up-futures", {"session_corrections": [[20300110, "0900-1200"]]}, "none",
             {"session_corrections": ["20300110 0900-1200"]}),
            ("made-up-futures", {"session_corrections": [[20300110, "dayoff"]]}, "own",
             {"session_holidays": [20300110], "session_corrections": []}),
            # null and an empty text say nothing.
            ("made-up-shares", {"mintick": None, "timezone": "", "session": None, "session_holidays": None}, "profile",
             REACHED)):
        own.write_text(json.dumps(record))
        answers = play("--market-profile", profile, "--syminfo", own)
        for report, _, facts in answers:
            held(facts, reached, record)
            assert report["applied_runtime"]["market_profile"]["days_off"] == days_off, (record, report)
        assert answers[0][0]["applied_runtime"] == answers[1][0]["applied_runtime"], (record, answers)

    # With another time zone and no hours beside it none would be left.
    own.write_text(json.dumps({"timezone": "Etc/GMT+4"}))
    for report, _, facts in play("--market-profile", "made-up-shares", "--syminfo", own, code=2):
        assert report["error"] == ZONE_ALONE and report["code"] == "run_request_invalid" and facts is None, report


def live_runs(program, library, work):
    """pineforge-live as one call, what a ledger of it has noted, and the folder of its profiles. The calls take the
    day of their history and those of their feed from trade()."""
    program = installed(program, work)
    warmup, feed = work / "warmup.csv", work / "feed.jsonl"

    def trade(before, *days):
        write_csv(warmup, bars(before))
        feed.write_text("".join(json.dumps({"type": "bar", "bar": bar}) + "\n" for bar in bars(*days)))

    def play(ledger, *options, code=0):
        command = [program, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--mode", "bars",
                   "--script-tf", "60", "--ledger", work / ledger, *options]
        result, facts = run(command, work / "facts.json", code)
        return result.stderr, facts

    def noted(ledger):
        """The facts that the ledger has noted."""
        with sqlite3.connect(work / ledger) as store:
            return json.loads(store.execute("SELECT market_profile FROM metadata").fetchone()[0])

    trade(0, 1)
    return play, noted, trade, program.parents[1] / FOLDER


def dates(runner, live_program, library, work):
    """The hours of single dates are joined, date by date. What the user says of a date counts, on the line ahead of the
    file, and the other dates stay. The three programs go by one table, and they say from whom the dates are."""
    backtest, (play, noted, _, _) = backtests(runner, library, work), live_runs(live_program, library, work)
    tenth, the_17th, the_24th = "20300110 0900-1200", "20300117 0900-1200", "20300124 0900-1300"
    listed = [[int(day), hours] for day, hours in map(str.split, (tenth, the_17th, the_24th))]
    for folder in work.glob(f"*/{FOLDER}"):
        (folder / "made-up-shares.json").write_text(
            json.dumps({"profile": HEAD, "syminfo": {**FACTS, "session_corrections": listed}}))
    own, symbol = work / "own.json", ("--symbol", "MADEUP:ONE")
    options = ("--market-profile", "made-up-shares", "--syminfo", own)
    all_days = {"symbol_calendar_days": 2, **{f"symbol_calendar_{name}:{day}": MONDAY + (24 * day + hour) * HOUR
                                              for day in (0, 1) for name, hour in (("open", 0), ("close", 6))}}

    def january(days):
        return [20300100 + day for day in days]

    # What the user's file says, the days off and the dates with hours of their own that the strategy gets, and which of
    # the latter are the profile's, which are the user's, and on which the user's word has replaced the profile's.
    for number, (what, record, off, hours, sources) in enumerate((
            ("nothing", {}, [1, 15], [tenth, the_17th, the_24th], ([10, 17, 24], [], [])),
            ("an empty list", {"session_corrections": []},
             [1, 15], [tenth, the_17th, the_24th], ([10, 17, 24], [], [])),
            ("a new date", {"session_corrections": [[20300131, "0900-1200"]]},
             [1, 15], ["20300131 0900-1200", tenth, the_17th, the_24th], ([10, 17, 24], [31], [])),
            ("other hours for one", {"session_corrections": [[20300117, "1000-1200"]]},
             [1, 15], ["20300117 1000-1200", tenth, the_24th], ([10, 24], [17], [17])),
            ("the usual hours for one", {"session_corrections": [[20300117, "0900-1500"]]},
             [1, 15], ["20300117 0900-1500", tenth, the_24th], ([10, 24], [17], [17])),
            ("a day off on one", {"session_holidays": [20300117]}, [17], [tenth, the_24th], ([10, 24], [], [17])),
            ("a day off by the word for it", {"session_corrections": [[20300117, "DAYOFF"]]},
             [1, 15, 17], [tenth, the_24th], ([10, 24], [17], [17])),
            ("hours for a day off", {"session_corrections": [[20300115, "0900-1200"]]},
             [1], ["20300115 0900-1200", tenth, the_17th, the_24th], ([10, 17, 24], [15], [15])),
            # The profile's dates go with its usual hours, with its time zone and beside a list of all trading days.
            ("another session", {"session": "0900-1500:234567", "session_corrections": [[20300131, "0900-1200"]]},
             [1, 15], ["20300131 0900-1200"], ([], [31], [])),
            ("another time zone", {"timezone": "Etc/GMT+4", "session": "1000-1600",
                                   "session_corrections": [[20300131, "1000-1300"]]},
             [1, 15], ["20300131 1000-1300"], ([], [31], [])),
            ("all trading days", {"syminfo_metadata": all_days}, [], [], ([], [], [])))):
        own.write_text(json.dumps(record))
        reached = {"session_holidays": january(off), "session_corrections": hours}
        source = dict(zip(("profile", "own", "set_over_it"), map(january, sources)))
        answers = backtest(*options)
        for report, _, facts in answers:
            held(facts, reached, what)
            market = report["applied_runtime"]["market_profile"]
            assert market.get("session_corrections") == source, (what, "expected", source, "got", market)
        assert answers[0][0]["applied_runtime"] == answers[1][0]["applied_runtime"], (what, answers)
        screen, facts = play(f"ledger-{number}", *options, *symbol)
        held(facts, reached, (what, "live"))
        of_profile, of_user, over = map(len, sources)
        said = f"; days with hours of their own: {of_profile} of the profile's and {of_user} of yours"
        assert screen.count(said) == bool(of_user and (of_profile or over)), (what, screen)

    # A date on the line goes before the same one in the file. The ledger has all of them, and goes on with them.
    own.write_text(json.dumps({"session_corrections": [[20300117, "0900-1300"], [20300131, "0900-1200"]]}))
    line = (*options, *symbol, "--syminfo", "session_corrections=20300117=1000-1200")
    joined = ["20300117 1000-1200", "20300131 0900-1200", tenth, the_24th]
    screen, facts = play("line", *line)
    held(facts, {"session_corrections": joined}, "the line, the file and the profile")
    assert "; days with hours of their own: 2 of the profile's and 2 of yours" in screen, screen
    assert noted("line")["run"]["session_corrections"] == [day.split() for day in joined], noted("line")
    play("line", *line)

    # What is no list is refused, not passed over for the profile's.
    own.write_text(json.dumps({"session_corrections": "20300131=0900-1200"}))
    words = "syminfo.session_corrections must be an array"
    for report, _, facts in backtest(*options, code=1):
        assert words in report["error"] and facts is None, report
    screen, facts = play("refused", *options, *symbol, code=1)
    assert words in screen and facts is None, screen


def live(_runner, program, library, work):
    play, noted, trade, _ = live_runs(program, library, work)
    own = work / "own=.json"
    profile = ("--market-profile", "made-up-shares", "--symbol", "MADEUP:ONE")

    # The file that a backtest takes. Its path has a "=" in it, behind the last "/".
    own.write_text(json.dumps({"syminfo": {
        "tickerid": "MADEUP:TWO", "pro_name": "MADEUP:TWO1!", "root": "TWO", "type": "stock", "timezone": "Etc/GMT+5",
        "session": "0900-1500", "mintick": 0.05, "sector": "water", "closing_prints": True,
        "session_holidays": [20300110], "session_corrections": [[20300107, "0900-1500"], [20300108, "0900-1500"]]}}))
    from_file = {"tickerid": "MADEUP:TWO", "ticker": "TWO", "text pro_name": "MADEUP:TWO1!", "text root": "TWO",
                 "type": "stock", "timezone": "Etc/GMT+5", "session": "0900-1500", "mintick": 0.05,
                 "text sector": "water", "number closing_prints": 1, "session_holidays": [20300110],
                 "session_corrections": ["20300107 0900-1500", "20300108 0900-1500"]}
    screen, facts = play("file", "--syminfo", own)
    held(facts, from_file, "a file alone")
    assert "notice: market profile" not in screen, screen
    # A pair on the line goes before the file, on either side of it, and so do the options of their own. The other names
    # of an ID go with it. The days with hours of their own stay: they are the user's words as well.
    pair = ("--syminfo", "mintick=0.25")
    for ledger, options in (("behind", ("--syminfo", own, *pair)), ("ahead", (*pair, "--syminfo", own))):
        held(play(ledger, *options)[1], {**from_file, "mintick": 0.25}, ledger)
    held(play("options", "--syminfo", own, "--symbol", "MADEUP:ONE", "--session", "0900-1600")[1],
         {**from_file, "tickerid": "MADEUP:ONE", "ticker": "ONE", "text pro_name": "", "text root": "",
          "session": "0900-1600"}, "options of their own")

    # The profile, and values of the user's own over it.
    screen, facts = play("profile", *profile)
    held(facts, {**REACHED, **UNTIL, "tickerid": "MADEUP:ONE"}, "the profile alone")
    said = "pineforge-live: notice: market profile made-up-shares, checked on 2030-01-05, days off "
    assert screen.count(said + "up to 2030-03-29\n") == 1, screen
    text = json.dumps(PROFILES["made-up-shares"], indent=2)
    # expectation corrected: five parts -> six, because a refusal names what a later start has otherwise, also of what
    # stands on the line (runner/README.md). In "run" all facts of the run are texts, as the line has them.
    texts = {"tickerid": "MADEUP:ONE", "mintick": "0.01", "session_holidays": ["20300101", "20300115"],
             "session_corrections": [["20300110", "0900-1200"]]}
    note = {"name": "made-up-shares", "sha256": hashlib.sha256(text.encode()).hexdigest(), "profile": HEAD,
            "facts": FACTS, "syminfo": FACTS, "run": {**FACTS, **texts}}
    assert noted("profile") == note, noted("profile")
    screen, facts = play("over", *profile, *pair, "--syminfo", "session_holidays=20300110")
    held(facts, {**REACHED, **NO_END, "mintick": 0.25, "price_steps": [], "price_limits": [],
                 "session_holidays": [20300110], "session_corrections": []}, "values over the profile")
    assert screen.count(said + "of your own; your own values go before its mintick, variable_tick_size, "
                        "session_holidays, session_corrections\n") == 1, screen

    # A profile without days off: the start says what to do, unless the user has named some.
    futures = ("--market-profile", "made-up-futures", "--symbol", "MADEUP:ONE")
    for ledger, said, warned in (("none", (), 1), ("short", ("--syminfo", "session_corrections=20300115=0900-1200"), 1),
                                 ("word", ("--syminfo", "session_corrections=20300115=dayoff"), 0),
                                 ("named", ("--syminfo", "session_holidays=20300115"), 0)):
        screen, _ = play(ledger, *futures, *said)
        assert screen.count(f"pineforge-live: {NO_DAYS_OFF}\n") == warned, (ledger, screen)

    # The ledger keeps that word as long as it is true. Behind a start that has the days off it is neither on the screen
    # nor in the ledger.
    def warned_of():
        with sqlite3.connect(work / "none") as store:
            listed = store.execute("SELECT run_warnings FROM metadata").fetchone()[0]
        return [entry["code"] for entry in json.loads(listed or "[]")]

    assert "market_profile_days_off" in warned_of(), warned_of()
    screen, _ = play("none", *futures, "--syminfo", "session_holidays=20300115")
    assert "days off in it" not in screen and "market_profile_days_off" not in warned_of(), (warned_of(), screen)

    # A run whose last bar lies behind the profile's days off hears it at its start.
    trade(84, 85)
    screen, _ = play("late", *profile)
    assert screen.count("pineforge-live: warning: the days off of the market profile made-up-shares end with "
                        "2030-03-29, and the last bar is of 2030-04-01.") == 1, screen

    # The refusal of a bar at 08:00, ahead of these hours, says how to run a chart with early and late bars. Whoever
    # chose a profile has told the hours of the chart (runner/README.md, "Warmup and feeds").
    early = MONDAY + 23 * HOUR  # on Tuesday, behind the bars of Monday
    write_csv(work / "warmup.csv", [*bars(0), {**bars(1)[0], "ts_open": early}, *bars(1)])
    hours = ("--symbol", "MADEUP:ONE", "--timezone", "Etc/GMT+5", "--session", "0900-1500")
    for options, advised in ((hours, True), (profile, False)):
        screen, _ = play("early", *options, code=1)
        assert f"The market is closed at timestamp {early}" in screen, screen
        assert ("If the chart has early and late bars, give the run its whole day" in screen) == advised, screen

    for options, words in (
            (("--market-profile", "nowhere", "--symbol", "MADEUP:ONE"),
             '--market-profile: there is no market profile "nowhere"; there are made-up-futures, made-up-shares, '
             "round-the-clock"),
            ((*profile, "--timezone", "Etc/GMT+4"), ZONE_ALONE),
            (("--syminfo", "mintick", "--symbol", "MADEUP:ONE"), "--syminfo mintick is neither KEY=VALUE nor a file"),
            (("--syminfo", own, "--syminfo", own), "--syminfo takes one file"),
            (("--market-profile", "made-up-shares", "--native-config", own), "native-config refuses --market-profile")):
        screen, _ = play("refused", *options, code=1)
        assert f"pineforge-live: {words}" in screen, (options, screen)
        assert not (work / "refused").exists(), options


def ledger(_runner, program, library, work):
    """A live run goes on for months, and an update of PineForge can bring a changed profile. The run goes on with its
    ledger then: by the facts that it began with, and by the profile's days from that of its last bar on. What the user
    changes stops the start, and the refusal names it (runner/README.md, "A market profile can change")."""
    play, noted, _, folder = live_runs(program, library, work)
    own, few, symbol = work / "own.json", {"sector": "water", "pointvalue": 2}, ("--symbol", "MADEUP:ONE")
    own.write_text(json.dumps(few))
    profile = ("--market-profile", "made-up-shares", "--syminfo", own, *symbol)

    def changed(days_off_until=HEAD["days_off_until"], **facts):
        (folder / "made-up-shares.json").write_text(json.dumps(
            {"profile": {**HEAD, "days_off_until": days_off_until}, "syminfo": {**FACTS, **facts}}))

    def goes_by(facts):
        """The ledger has noted these facts of the profile, and them with those of the user's file."""
        note = noted("ledger")
        assert (note["facts"], note["syminfo"]) == (facts, {**few, **facts}), note

    play("ledger", *profile)
    goes_by(FACTS)

    # A day off joins the profile ahead of the last bar. It counts from here on, and one start says so.
    more = [20300101, 20300115, 20300118]
    changed(session_holidays=more)
    joined = "notice: the market profile has other days ahead now: session_holidays new 20300118\n"
    for count in (1, 0):
        screen, _ = play("ledger", *profile)
        assert screen.count(joined) == count and "other facts now" not in screen, screen
        goes_by({**FACTS, "session_holidays": more})

    # expectation corrected: a day of the past that is gone from the profile stopped the start -> the run goes on by its
    # own facts, because nobody may lose a ledger by an update of PineForge (runner/README.md). Each start says it.
    changed(mintick=0.05, session="0900-1600", session_holidays=[20300115, 20300118])
    others = ("notice: the market profile has other facts now, and the ledger goes on with its own: mintick 0.01 -> "
              "0.05; session 0900-1500 -> 0900-1600; session_holidays gone 20300101. A new ledger takes the "
              "profile's\n")
    for _ in range(2):
        (work / "ledger.state").unlink(missing_ok=True)  # the strategy writes its facts only where it begins anew
        screen, facts = play("ledger", *profile)
        assert screen.count(others) == 1 and "other days ahead now" not in screen, screen
        held(facts, {**REACHED, "session_holidays": more, "text sector": "water", "pointvalue": 2}, "its own facts")
        goes_by({**FACTS, "session_holidays": more})

    # The user's own changes: another value, another day of the past, no profile any more, another one.
    for options, named in (
            ((*profile, "--syminfo", "mintick=0.25"),
             "mintick 0.01 -> 0.25; variable_tick_size 0.01 10 0.05 -> none"),
            ((*profile, "--syminfo", "session_holidays=20300104"),
             "session_holidays new 20300104; session_holidays gone 20300101"),
            (("--syminfo", own, *symbol), "session 0900-1500 -> none"),
            (("--market-profile", "made-up-futures", "--syminfo", own, *symbol), "type stock -> futures")):
        screen, _ = play("ledger", *options, code=1)
        refusal = screen.splitlines()[-1]
        assert "native ledger deployment identity or schema mismatch" in refusal, screen
        assert named in refusal.partition("; this start has other facts than the ledger's run: ")[2], (options, screen)
        goes_by({**FACTS, "session_holidays": more})

    # A note of the first version doesn't have the facts of the whole run. The ledger goes on with it as well.
    first = noted("ledger")
    del first["run"]
    store = sqlite3.connect(work / "ledger")
    with store:
        store.execute("UPDATE metadata SET market_profile=?", (json.dumps(first),))
    store.close()
    screen, _ = play("ledger", *profile)
    assert others in screen and "run" in noted("ledger"), screen

    # The note is a file of all facts, too: with it in the place of the profile and of the user's file the run goes on.
    kept = work / "kept.json"
    kept.write_text(json.dumps(noted("ledger")))
    play("ledger", "--syminfo", kept, *symbol)
    screen, _ = play("ledger", "--syminfo", kept, *symbol, "--syminfo", "sector=glass", code=1)
    assert "; this start has other facts than the ledger's run: sector water -> glass" in screen, screen

    # A new ledger takes the facts of today. Its run comes to the end of the profile's days off, and says so once.
    changed("2030-01-07", mintick=0.05, session_holidays=[20300115])
    screen, facts = play("new", *profile)
    held(facts, {"mintick": 0.05, "session_holidays": [20300115]}, "a new ledger")
    assert "other facts now" not in screen and screen.count(
        "warning: the days off of the market profile made-up-shares end with 2030-01-07, and the last bar is of "
        "2030-01-08.") == 1, screen


def closing(_runner, program, library, work):
    """The exchange closes at short notice on Thursday, 17 January 2030. No profile can know that day, so the next bar
    is refused, and the refusal has the words to type. With them the ledger goes on, and the profile's days off count as
    before. A list of one's own in session_holidays takes their place (docs/pages/configuration.md)."""
    play, _, trade, _ = live_runs(program, library, work)
    profile = ("--market-profile", "made-up-shares", "--symbol", "MADEUP:ONE")
    trade(7, 9)  # Monday and Wednesday: the Tuesday is a day off of the profile
    play("ledger", *profile)
    trade(7, 9, 11)
    screen, _ = play("ledger", *profile, code=1)
    assert "the first missing bar opens at 2030-01-17 09:00" in screen, screen
    line = re.search(r"session_corrections, beside all other days off .*: a day off as (\S+), a short day with", screen)
    assert line and line[1] == "20300117=DAYOFF", screen

    screen, _ = play("ledger", *profile, "--syminfo", "session_holidays=20300117", code=1)
    assert "session_holidays gone 20300101" in screen, screen

    named = (*profile, "--syminfo", f"session_corrections={line[1]}")
    play("ledger", *named)
    (work / "ledger.state").unlink(missing_ok=True)  # the strategy writes its facts only where it begins anew
    _, facts = play("ledger", *named)
    held(facts, {**UNTIL, "session_holidays": [20300101, 20300115, 20300117],
                 "session_corrections": ["20300110 0900-1200"]}, "the day beside those of the profile")


def names(runner, live_program, _library, work):
    for program in (installed(runner, work), installed(live_program, work)):
        result, _ = run([program, "--list-market-profiles"])
        assert result.stdout == (
            "made-up-futures: Made-up futures; 0900-1500 Etc/GMT+5; checked on 2030-01-04; no days off in it, name all "
            "of them in session_holidays, also those of the same year ahead of your first bar, such as 1 January\n"
            "made-up-shares: Made-up shares; 0900-1500 Etc/GMT+5; checked on 2030-01-05; days off up to 2030-03-29\n"
            "round-the-clock: Made-up coins; 24x7 UTC; checked on 2030-01-06; no days off\n"), result.stdout
        result, _ = run([program, "--show-market-profile", "round-the-clock"])
        assert result.stdout == json.dumps(PROFILES["round-the-clock"], indent=2) + "\n", result.stdout
        result, _ = run([program, "--show-market-profile", "nowhere"], code=2)
        assert not result.stdout and result.stderr == (
            f'{program.name}: --show-market-profile: there is no market profile "nowhere"; there are made-up-futures, '
            "made-up-shares, round-the-clock\n"), result


def starts(runner, live_program, library, work, rows, tf, ledger="ledger", chart_tf=None):
    """The three programs, each with its options for a run over these bars. The live run ends behind them."""
    chart, feed = work / "chart.csv", work / "feed.jsonl"
    write_csv(chart, rows)
    feed.write_text("")
    frames = ("--input-tf", tf, "--script-tf", chart_tf or tf)
    backtest = ("--so", library, "--ohlcv", chart, *frames)
    return ((runner, backtest), (DOCKER / "run_json.py", backtest),
            (live_program, ("run", "--strategy", library, "--warmup", chart, "--feed", feed, "--mode", "bars",
                            *frames, "--symbol", "MADEUP:ONE", "--ledger", work / ledger)))


def started(program, options):
    return [*([sys.executable, "-B"] if program.suffix == ".py" else []), program, *options]


def plan(runner, live_program, library, work):
    """--memory-plan counts the facts of a profile as it counts the same ones in a file, and a run with a long list of
    them starts with the size that the plan names."""
    days_off = [int((date(2031, 1, 1) + timedelta(day)).strftime("%Y%m%d")) for day in range(2_000)]
    facts_of_both = {**FACTS, "session_holidays": days_off}
    text = json.dumps({"profile": HEAD, "syminfo": facts_of_both})
    own, numbered = work / "own.json", work / "numbered.json"
    own.write_text(text)
    numbered.write_text(json.dumps({"profile": HEAD, "syminfo": {**facts_of_both, "days_off_until": 20300329}}))
    for program, options in starts(runner, live_program, library, work, bars(0), "60"):
        place = installed(program, work)
        (place.parents[1] / FOLDER / "made-up-shares.json").write_text(text)
        command, profile = started(place, options), ("--market-profile", "made-up-shares")
        # The facts count in one of these two parts. The others can differ by some pages from start to start.
        # expectation corrected: the file with the same facts -> in two programs the one with a number more, because the
        # engine is told up to which day the days off of a profile go (UNTIL). pineforge-run goes by the facts' text.
        counted = []
        for said in (profile, ("--syminfo", own if program == runner else numbered)):
            document = json.loads(run([*command, *said, "--memory-plan"])[0].stdout)
            counted.append((document["engine"], document["report"]))
        assert counted[0] == counted[1], (place.name, "engine and report with a profile and with a file", counted)
        _, facts = run([*command, *profile, "--process-memory-limit", "auto"], work / "facts.json")
        held(facts, {"session_holidays": days_off}, place.name)


def sisters(runner, live_program, library, work):
    """A market can have two profiles: one for its regular hours alone, and one with the early and late bars, too. Each
    program names the other one where the chart calls for it. A backtest goes on, and pineforge-live, which refuses
    bars that don't fit the hours, says it ahead of the refusal."""
    day = {"type": "stock", "timezone": "Etc/GMT+5", "session": "0900-1500", "extended_hours": "0700-1800",
           "mintick": 0.01, "session_holidays": [20300101]}
    whole_day = {**day, "session": "0700-1800", "session_kind": "extended", "regular_hours": "0900-1500"}
    places, own = {}, work / "own.json"
    for program in (runner, DOCKER / "run_json.py", live_program):
        places[program] = installed(program, work)
        for name, sister, facts in (("one-day", "one-day-extended", day), ("one-day-extended", "one-day", whole_day)):
            (places[program].parents[1] / FOLDER / f"{name}.json").write_text(
                json.dumps({"profile": {**HEAD, "sister": sister}, "syminfo": facts}))

    weekdays = [count for count in range(28) if count % 7 < 5]
    usual, early_and_late = bars(*weekdays), bars(*weekdays, hours=range(-2, 9))
    take_extended = ("the market profile one-day is for the regular hours alone. If your data have early or late bars, "
                     "take one-day-extended.")
    take_regular = ("the market profile one-day-extended is for data with early and late bars. If yours have the "
                    "regular hours alone, take one-day.")
    on_days = ("the market profile one-day-extended is for a chart of minutes or hours. The days that the run joins "
               "from shorter bars have the early and late ones in them, too, and those that a script requests on "
               "TradingView don't. For a chart of days or longer take one-day.")
    for number, (profile, rows, chart_tf, facts, words, refused) in enumerate((
            ("one-day", early_and_late, "60", {}, take_extended, 1),
            ("one-day", usual, "60", {}, None, 0),
            ("one-day-extended", usual, "60", {}, take_regular, 1),
            ("one-day-extended", early_and_late, "60", {}, None, 0),
            # A chart of days has the regular hours alone, so the first one is right there, whatever the bars are.
            ("one-day", early_and_late, "1D", {}, None, 1),
            ("one-day-extended", early_and_late, "1D", {}, on_days, 0),
            # Beside hours of the user's own neither is named.
            ("one-day", early_and_late, "60", {"session": "0900-1500"}, None, 1))):
        own.write_text(json.dumps(facts))
        for program, options in starts(runner, live_program, library, work, rows, "60", f"ledger-{number}", chart_tf):
            live_run = program == live_program
            result, _ = run([*started(places[program], options), "--market-profile", profile, "--syminfo", own],
                            code=refused if live_run else 0)
            said = [line.split("warning: ", 1)[1] for line in result.stderr.splitlines()
                    if "warning: the market profile " in line]
            assert said == [words] * (words is not None), (number, program.name, words, result.stderr)
            if not live_run:
                assert json.loads(result.stdout)["diagnostics"].get("notes", []) == said, (number, program.name, said)


def shipped(runner, live_program, library, work):
    """Each profile that comes with this version has the form that its folder's README gives, and each program starts a
    run with it. Whether its values are right isn't asked here."""
    files = sorted((DOCKER.parent / FOLDER).glob("*.json"))
    assert files, "no profile comes with this version"
    subprocess.run(["cmake", "--install", runner.parents[1], "--component", "batch", "--prefix", work / "installed"],
                   check=True, capture_output=True)
    installed_files = {file.name for file in (work / "installed" / FOLDER).iterdir()}
    assert {file.name for file in files} <= installed_files, installed_files
    must = ("type", "timezone", "session", "mintick")
    may = ("session_kind", "regular_hours", "extended_hours", "pricescale", "minmove", "variable_tick_size",
           "pointvalue", "qty_step", "mincontract", "currency", "country", "session_holidays", "session_corrections")
    for file in files:
        name, document = file.stem, json.loads(file.read_text())
        head, facts = document["profile"], document["syminfo"]
        assert re.fullmatch("[a-z0-9]+(-[a-z0-9]+)*", name) and set(document) == {"profile", "syminfo"}, name
        own = {*HEAD, "closed_at_short_notice"}
        assert own <= set(head) <= {*own, "sister"} and head["name"] and head["source"], (name, head)
        # The days of an open list go out with its licence.
        for open_list in re.findall(r"open list (\w+ [\d.]*\d)", head["source"]):
            texts = {f"{open_list.replace(' ', '-')}-{text}" for text in ("LICENSE", "NOTICE")}
            assert texts <= installed_files, (name, texts)
        assert {*must} <= set(facts) <= {*must, *may}, (name, facts)
        assert not any(value in (None, "") for value in facts.values()), (name, facts)

        # Two profiles of one market name each other, and one of them has the early and late bars.
        if "sister" in head:
            other = json.loads((file.parent / f"{head['sister']}.json").read_text())
            assert other["profile"].get("sister") == name, (name, head, other["profile"])
            kinds = [one.get("session_kind", "regular") for one in (facts, other["syminfo"])]
            assert sorted(kinds) == ["extended", "regular"], (name, kinds)

        # Both lists of days are sorted, no date stands there twice, and the head says up to which day they reach. The
        # first trading day behind it can have hours of its own: its night begins ahead of it.
        off, short = facts.get("session_holidays", []), facts.get("session_corrections", [])
        days, until = off + [day for day, _ in short], head["days_off_until"]
        assert off == sorted(off) and short == sorted(short) and len(set(days)) == len(days), (name, days)
        assert not any(hours.strip().upper() == "DAYOFF" for _, hours in short), (name, short)
        for day in filter(None, (head["checked"], until)):
            assert date.fromisoformat(day).isoformat() == day, (name, day)
        assert bool(days) == bool(until), (name, until)
        if until:
            end = date.fromisoformat(until)
            late = [one for one in short if one[0] > int(f"{end:%Y%m%d}")]
            assert off[-1] <= int(f"{end:%Y%m%d}") and len(late) < 2, (name, until, late)
            assert all("F" in hours and day <= int(f"{end + timedelta(days=7):%Y%m%d}") for day, hours in late), (name, late)

        # The days that were closed at short notice are dates, sorted, each of them once.
        sudden = head["closed_at_short_notice"]
        assert sudden == sorted(set(sudden)), (name, sudden)
        assert all(datetime.strptime(str(day), "%Y%m%d").year > 1999 for day in sudden), (name, sudden)

        # Six minutes from the first opening that the hours name, on a Wednesday.
        opening = facts["session"][:4]
        hour, minute = divmod(int(opening), 100) if opening.isdigit() else (0, 0)
        first = int(datetime(2030, 1, 9, hour, minute, tzinfo=ZoneInfo(facts["timezone"])).timestamp()) * 1000
        rows = [dict(ts_open=first + count * 60_000, o=100, h=100, l=100, c=100, v=1) for count in range(6)]
        for program, options in starts(runner, live_program, library, work, rows, "1", name):
            _, reached = run([*started(program, options), "--market-profile", name], work / "facts.json")
            held(reached, {key: facts[key] for key in (*must, "session_kind", "regular_hours", "extended_hours",
                                                       "pointvalue", "currency") if key in facts}, (name, program.name))


if __name__ == "__main__":
    case, *arguments = sys.argv[1:]
    cases = {one.__name__: one
             for one in (history, together, dates, live, ledger, closing, names, plan, sisters, shipped)}
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        cases[case](*map(Path, arguments), Path(directory))
