# SPDX-License-Identifier: Apache-2.0
"""A market profile gives the facts of a symbol's market, and the user's own values go before it, name by name
(docs/pages/configuration.md, "The facts of a market").

  python3 tests/test_market_profiles.py history|live|names PINEFORGE-RUN PINEFORGE-LIVE LIBRARY
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import sqlite3
import subprocess
import sys
import tempfile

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
PROFILES = {"made-up-shares": {"profile": HEAD, "syminfo": FACTS},
            "round-the-clock": {"profile": {"name": "Made-up coins", "checked": "2030-01-06"},
                                "syminfo": {"type": "crypto", "timezone": "UTC", "session": "24x7"}}}
# The same facts as the strategy finds them.
REACHED = {**{name: FACTS[name] for name in ("type", "timezone", "session", "extended_hours", "mintick", "currency",
                                             "session_holidays")},
           "price_steps": [0.01, 0.05], "price_limits": [10], "session_corrections": ["20300110 0900-1200"]}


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
        environment.update(PINEFORGE_TEST_FACTS=str(facts), PINEFORGE_TEST_NAMES="closing_prints,sector")
    result = subprocess.run(list(map(str, command)), capture_output=True, text=True, env=environment)
    assert result.returncode == code, (command, result.returncode, result.stdout[-2000:], result.stderr[-2000:])
    return result, json.loads(facts.read_text()) if facts is not None and facts.exists() else None


def bars(*days):
    """Six bars of an hour on each of these days, counted from that Monday."""
    return [dict(ts_open=MONDAY + (24 * day + hour) * HOUR, o=100, h=101, l=99, c=100, v=1)
            for day in days for hour in range(6)]


def held(facts, expected, what):
    got = {name: facts[name] for name in expected}
    assert got == expected, (what, "expected", expected, "got", got)


def told(set_over_it=(), days_off="profile"):
    """What a report says of the profile: its own head, its sum, and what the user has set over it."""
    text = json.dumps(PROFILES["made-up-shares"], indent=2)
    return {"name": "made-up-shares", "words": HEAD["name"], "checked": HEAD["checked"],
            "days_off_until": HEAD["days_off_until"], "source": HEAD["source"],
            "sha256": hashlib.sha256(text.encode()).hexdigest(), "set_over_it": list(set_over_it), "days_off": days_off}


def history(runner, _live, library, work):
    chart, own = work / "chart.csv", work / "own.json"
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

    # Nothing chosen: the report has no word of a profile, and the engine's own values count.
    for report, screen, facts in play():
        assert "market_profile" not in report["applied_runtime"] and "made-up" not in screen, (report, screen)
        held(facts, {"type": "crypto", "session": "24x7", "mintick": 0.01, "session_holidays": []}, "nothing chosen")

    # The profile alone.
    answers = play("--market-profile", "made-up-shares")
    for report, _, facts in answers:
        held(facts, REACHED, "the profile alone")
        assert report["applied_runtime"]["market_profile"] == told(), report["applied_runtime"]
        assert "notes" not in report["diagnostics"], report["diagnostics"]
    assert answers[0][0]["applied_runtime"] == answers[1][0]["applied_runtime"], answers

    # A price step of the user's own takes the place of the step and of the table by price. The user's list of days
    # off takes the place of the profile's, and the 10th leaves the profile's days with hours of their own.
    own.write_text(json.dumps({"mintick": 0.25, "session_holidays": [20300110], "sector": "water"}))
    answers = play("--market-profile", "made-up-shares", "--syminfo", own)
    for report, _, facts in answers:
        held(facts, {**REACHED, "mintick": 0.25, "price_steps": [], "price_limits": [], "session_holidays": [20300110],
                     "session_corrections": [], "text sector": "water"}, "beside a file")
        assert report["applied_runtime"]["market_profile"] == told(
            ("mintick", "variable_tick_size", "session_holidays", "session_corrections"), "own"), report
    assert answers[0][0]["applied_runtime"] == answers[1][0]["applied_runtime"], answers

    # The chart goes on to 1 April, a Monday, and the profile's days off end with 29 March.
    end = ("the days off of the market profile made-up-shares end with 2030-03-29, and the last bar is of 2030-04-01. "
           "Behind that day each weekday counts as a trading day. Give a whole list of your own in session_holidays.")
    for report, screen, _ in play("--market-profile", "made-up-shares", days=(0, 84)):
        assert report["diagnostics"]["notes"] == [end] and screen.count(f"warning: {end}\n") == 1, (report, screen)
    for report, screen, _ in play("--market-profile", "made-up-shares", "--syminfo", own, days=(0, 84)):
        assert "notes" not in report["diagnostics"] and end not in screen, "the user's list has no such end"

    # A name that isn't there.
    for report, _, facts in play("--market-profile", "made-up-share", code=2):
        assert report["code"] == "run_request_invalid" and facts is None, (report, facts)
        assert report["error"] == ('--market-profile: there is no market profile "made-up-share"; there are '
                                   "made-up-shares, round-the-clock"), report


def live(_runner, program, library, work):
    program = installed(program, work)
    warmup, feed, facts_file, own = work / "warmup.csv", work / "feed.jsonl", work / "facts.json", work / "own=.json"
    write_csv(warmup, bars(0))
    feed.write_text("".join(json.dumps({"type": "bar", "bar": bar}) + "\n" for bar in bars(1)))
    profile = ("--market-profile", "made-up-shares", "--symbol", "MADEUP:ONE")

    def play(ledger, *options, code=0):
        result, facts = run([program, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--mode",
                             "bars", "--script-tf", "60", "--ledger", work / ledger, *options], facts_file, code)
        return result.stderr, facts

    def noted(ledger):
        """The profile that the ledger has noted, or None where its table has no place for one."""
        with sqlite3.connect(work / ledger) as store:
            if "market_profile" not in [row[1] for row in store.execute("PRAGMA table_info(metadata)")]:
                return None
            return json.loads(store.execute("SELECT market_profile FROM metadata").fetchone()[0])

    # The file that a backtest takes. Its path has a "=" in it, behind the last "/".
    own.write_text(json.dumps({"syminfo": {
        "tickerid": "MADEUP:TWO", "type": "stock", "timezone": "Etc/GMT+5", "session": "0900-1500", "mintick": 0.05,
        "sector": "water", "closing_prints": True, "session_holidays": [20300110]}}))
    from_file = {"tickerid": "MADEUP:TWO", "ticker": "TWO", "type": "stock", "timezone": "Etc/GMT+5",
                 "session": "0900-1500", "mintick": 0.05, "text sector": "water", "number closing_prints": 1,
                 "session_holidays": [20300110]}
    screen, facts = play("file", "--syminfo", own)
    held(facts, from_file, "a file alone")
    assert "notice: market profile" not in screen and noted("file") is None, screen
    # A pair on the line goes before the file, on either side of it, and so do the options of their own.
    pair = ("--syminfo", "mintick=0.25")
    for ledger, options in (("behind", ("--syminfo", own, *pair)), ("ahead", (*pair, "--syminfo", own))):
        held(play(ledger, *options)[1], {**from_file, "mintick": 0.25}, ledger)
    days = [word for day in (20300107, 20300108) for word in ("--syminfo", f"session_corrections={day}=0900-1500")]
    held(play("options", "--syminfo", own, "--symbol", "MADEUP:ONE", "--session", "0900-1600", *days)[1],
         {**from_file, "tickerid": "MADEUP:ONE", "ticker": "ONE", "session": "0900-1600"}, "options of their own")

    # The profile, and values of the user's own over it.
    screen, facts = play("profile", *profile)
    held(facts, {**REACHED, "tickerid": "MADEUP:ONE"}, "the profile alone")
    said = "pineforge-live: notice: market profile made-up-shares, checked on 2030-01-05, days off "
    assert screen.count(said + "up to 2030-03-29\n") == 1, screen
    text = json.dumps(PROFILES["made-up-shares"], indent=2)
    note = {"name": "made-up-shares", "sha256": hashlib.sha256(text.encode()).hexdigest(), **PROFILES["made-up-shares"]}
    assert noted("profile") == note, noted("profile")
    screen, facts = play("over", *profile, *pair, "--syminfo", "session_holidays=20300110")
    held(facts, {**REACHED, "mintick": 0.25, "price_steps": [], "price_limits": [], "session_holidays": [20300110],
                 "session_corrections": []}, "values over the profile")
    assert screen.count(said + "of your own; your own values go before its mintick, variable_tick_size, "
                        "session_holidays, session_corrections\n") == 1, screen

    # The same ledger goes on with a day off that joins the profile ahead of the last bar, and notes the new profile.
    # When a day of the past is gone, the start is refused and the note stays. It is a file of facts: with it the ledger
    # goes on.
    file = program.parent.parent / FOLDER / "made-up-shares.json"

    def changed(holidays):
        profile = {"profile": HEAD, "syminfo": {**FACTS, "session_holidays": holidays}}
        file.write_text(json.dumps(profile))
        return {"name": "made-up-shares", "sha256": hashlib.sha256(file.read_bytes()).hexdigest(), **profile}

    ahead = changed([20300101, 20300115, 20300118])
    play("profile", *profile)
    assert noted("profile") == ahead, noted("profile")
    changed([20300115, 20300118])
    screen, _ = play("profile", *profile, code=1)
    assert "native ledger deployment identity or schema mismatch" in screen, screen
    assert noted("profile") == ahead, noted("profile")
    kept = work / "kept.json"
    kept.write_text(json.dumps(ahead))
    (work / "profile.state").unlink(missing_ok=True)  # the strategy writes its facts only where it begins anew
    _, facts = play("profile", "--syminfo", kept, "--symbol", "MADEUP:ONE")
    held(facts, {**REACHED, "session_holidays": [20300101, 20300115, 20300118]}, "the facts that the ledger has kept")

    # A run whose last bar lies behind the profile's days off hears it at its start.
    write_csv(warmup, bars(84))
    feed.write_text("".join(json.dumps({"type": "bar", "bar": bar}) + "\n" for bar in bars(85)))
    screen, _ = play("late", *profile)
    assert screen.count("pineforge-live: warning: the days off of the market profile made-up-shares end with "
                        "2030-03-29, and the last bar is of 2030-04-01.") == 1, screen

    for options, words in (
            (("--market-profile", "nowhere", "--symbol", "MADEUP:ONE"),
             '--market-profile: there is no market profile "nowhere"; there are made-up-shares, round-the-clock'),
            (("--syminfo", "mintick", "--symbol", "MADEUP:ONE"), "--syminfo mintick is neither KEY=VALUE nor a file"),
            (("--syminfo", own, "--syminfo", own), "--syminfo takes one file"),
            (("--market-profile", "made-up-shares", "--native-config", own), "native-config refuses --market-profile")):
        screen, _ = play("refused", *options, code=1)
        assert f"pineforge-live: {words}" in screen, (options, screen)
        assert not (work / "refused").exists(), options


def names(runner, live_program, _library, work):
    for program in (installed(runner, work), installed(live_program, work)):
        result, _ = run([program, "--list-market-profiles"])
        assert result.stdout == (
            "made-up-shares: Made-up shares; 0900-1500 Etc/GMT+5; checked on 2030-01-05; days off up to 2030-03-29\n"
            "round-the-clock: Made-up coins; 24x7 UTC; checked on 2030-01-06; no days off\n"), result.stdout
        result, _ = run([program, "--show-market-profile", "round-the-clock"])
        assert result.stdout == json.dumps(PROFILES["round-the-clock"], indent=2) + "\n", result.stdout
        result, _ = run([program, "--show-market-profile", "nowhere"], code=2)
        assert not result.stdout and result.stderr == (
            f'{program.name}: --show-market-profile: there is no market profile "nowhere"; there are made-up-shares, '
            "round-the-clock\n"), result


if __name__ == "__main__":
    case, *arguments = sys.argv[1:]
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        {"history": history, "live": live, "names": names}[case](*map(Path, arguments), Path(directory))
