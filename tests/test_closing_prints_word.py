# SPDX-License-Identifier: Apache-2.0
"""On hours with a break closing_prints=1 leaves open whether the feed sends a print there, too. A live run starts only
when it has been told, by the word last or the word all (runner/README.md, "Warmup and feeds").

  python3 tests/test_closing_prints_word.py PINEFORGE-LIVE LIBRARY

LIBRARY is native_live_declared_strategy.cpp. Prices are made up.
"""
import json
from pathlib import Path
import sqlite3
import subprocess
import sys
import tempfile

from native_live_chart_input_e2e import config_args, config_for, require_refusal
from native_live_report_e2e import write_csv
from test_native_live_declared_settings import declare
from test_native_live_several_days import MARKETS, bars_of, dates

QUARTER = 15 * 60_000


def history(market):
    """Bars of 15 minutes from Tuesday, 7 January 2025, to Thursday."""
    return [bar for _, bar in bars_of(market, "15", dates(market, "20250107", "20250109"))]


def with_prints_at_noon(bars):
    """One more bar at 12:00 behind each morning of Hong Kong, whose hours open again at 13:00."""
    result = []
    for bar, following in zip(bars, [*bars[1:], None]):
        result.append(bar)
        if following and following["ts_open"] - bar["ts_open"] == 5 * QUARTER:
            result.append(dict(ts_open=bar["ts_open"] + QUARTER, o=bar["c"], h=bar["c"], l=bar["c"], c=bar["c"], v=1))
    assert len(result) == len(bars) + 3, len(result)
    return result


def main():
    program, library = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(prefix="closing-prints-") as temporary:
        root = Path(temporary)
        warmup, feed, facts = root / "history.csv", root / "feed.jsonl", root / "facts.json"
        feed.write_text("")
        declare()

        def start(ledger, market, word=None, in_file=None, bars=None, hours=None, chart="15", mode="bars", rows=None):
            """One start on a chart of its history's bars, or of shorter `rows`. closing_prints stands on the line or in
            the file of facts."""
            zone, usual = MARKETS[market][:2]
            write_csv(warmup, bars or history(market))
            config = dict(config_for(chart), timezone=zone, session=hours or usual)
            if word is not None:
                config["syminfo"] = [*config["syminfo"], ["closing_prints", word]]
            command = [program, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--ledger",
                       root / ledger, "--mode", mode, *config_args(config)]
            if rows is not None:
                command += ["--input-tf", rows]
            if in_file is not None:
                facts.write_text(json.dumps({"closing_prints": in_file}))
                command += ["--syminfo", facts]
            return subprocess.run(list(map(str, command)), text=True, capture_output=True)

        for market, first, last in (("hong_kong", "12:00", "16:00"), ("taipei", "05:00", "13:45")):
            question = (f"pineforge-live: closing_prints=1 doesn't say enough on these hours: trading ends at {first} "
                        f"and at {last} ({MARKETS[market][0]}), and {last} is the day's last close. Set --syminfo "
                        f"closing_prints=last if the feed sends a print at {last} alone, or closing_prints=all if it "
                        "sends one at each of these times, and leave closing_prints out if it sends none")
            for number, said in enumerate((dict(word="1"), dict(word="true"), dict(in_file=1), dict(in_file=True))):
                ledger = f"{market}-asked-{number}"
                result = start(ledger, market, **said)
                assert result.returncode, f"{market}: closing_prints {said} starts on hours with a break unasked"
                require_refusal(result, question)
                assert not (root / ledger).exists(), (market, said, "a refused start left a ledger")
            for number, said in enumerate((dict(word="last"), dict(word="all"), dict(in_file="last"),
                                           dict(in_file="all"))):
                result = start(f"{market}-told-{number}", market, **said)
                assert result.returncode == 0, (market, said, result.stderr)
        # The ledger's note can stand in for the file, so it has the word and not its number.
        with sqlite3.connect(root / "taipei-told-2") as store:
            noted = json.loads(store.execute("SELECT market_profile FROM metadata").fetchone()[0])["syminfo"]
        result = start("taipei-told-2", "taipei", in_file=noted["closing_prints"])
        assert result.returncode == 0, ("a run doesn't go on by its ledger's own note", noted, result.stderr)
        # With the day session first both ends are named as well. Which one is the last is for the calendar to say.
        result = start("day-first", "taipei", word="1", hours="0845-1345,1500-0500")
        assert result.returncode == 1 and all(end in result.stderr for end in ("trading ends at", "13:45", "05:00")), (
            result.stderr)

        # No bar of a chart of days ends at noon. It has what trades there in its day, whichever prints the feed sends.
        days = [bar for _, bar in bars_of("hong_kong", "1D", dates("hong_kong", "20250107", "20250109"))]
        for name, chart in (("days", dict(bars=days)), ("days-of-trades", dict(bars=days, mode="ticks")),
                            ("days-of-minutes", dict(rows="15")),
                            ("days-with-noon", dict(rows="15", bars=with_prints_at_noon(history("hong_kong"))))):
            result = start(name, "hong_kong", word="1", chart="D", **chart)
            assert result.returncode == 0, f"a chart of days is asked about noon ({name}): {result.stderr}"

        # Hours can go on for a while behind a break. What trades there belongs to the bar before it, whatever is said.
        # So only the other breaks are asked about, such as the end of Taiwan's night.
        result = start("goes-on", "hong_kong", word="1", hours="0930-1200E0930-1206,1300-1600E1300-1611")
        assert result.returncode == 0, f"asked about a break behind which the hours go on: {result.stderr}"
        result = start("last-minute", "taipei", word="1", hours="1500-0500,0845-1345E0845-1346")
        assert result.returncode == 1 and "trading ends at 05:00 and at 13:45" in result.stderr, result.stderr

        # Without a break 1 says all of it. The ledger's identity holds the same for last, so its run goes on.
        for word in ("1", "last"):
            result = start("no-break", "new_york", word=word)
            assert result.returncode == 0, (word, result.stderr)

        # A history with prints at noon shows that the feed sends them, also on a chart of the feed's own bars.
        printed = with_prints_at_noon(history("hong_kong"))
        for word in ("1", "last"):
            require_refusal(start(f"noon-{word}", "hong_kong", word=word, bars=printed),
                            "pineforge-live: the history's bar of 2025-01-07 12:00 (Asia/Hong_Kong) is a closing print "
                            "in front of a break inside the trading day, but closing_prints says that prints come at "
                            "the last close of each trading day alone. If the feed sends one there, too, set --syminfo "
                            "closing_prints=all, else leave such bars out of the history")
        result = start("noon-all", "hong_kong", word="all", bars=printed)
        assert result.returncode == 0, result.stderr
    print("hours with a break: a live run asks which closing prints come, and last and all answer it PASS")


if __name__ == "__main__":
    main()
