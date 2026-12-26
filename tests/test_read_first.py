# SPDX-License-Identifier: Apache-2.0
"""What a reader has to know ahead of the figures stands ahead of them: `read_first` in the report
(docs/pages/report-schema.md, @ref report_read_first).

usage: test_read_first.py pineforge-run pineforge-live STRATEGY FACTS_STRATEGY PLANNER

Here it is the sentence on hours that are cut at midnight, for somebody who has copied them from a table and told nothing
else. Both programs that play history have it right ahead of `summary`, word for word as the `hint` of its warning, which
also has the line to write, and first on the screen: with a report of its own, with a file for the rows and with a chosen
range. A live run says it at its start. Then just that line is typed. The field and the warning are gone, and a chart of
days has one bar for each day of the market. The market is made up.
"""
import json
from pathlib import Path
import sys
import tempfile

from native_live_report_e2e import write_csv
from test_batch_converter_warnings import both_programs
from test_market_profiles import run, starts

CODE = "session_cut_at_midnight"
CUT = "0000-0400,0800-1300,1800-0000"
HOUR = 3_600_000
MONDAY = 1_893_974_400_000  # 7 January 2030 at midnight UTC
DAYS = [day for day in range(12) if day % 7 < 5]
# Ten trading days. The night of each begins on the evening before its date, and that of a Monday on Friday's.
ROWS = [{"ts_open": MONDAY + (24 * (day - 2 * (hour < 4 and day % 7 == 0)) + hour) * HOUR,
         "o": 100, "h": 101, "l": 99, "c": 100, "v": 1}
        for day in DAYS for hour in (*range(-6, 4), *range(8, 13))]
START, END = ROWS[0]["ts_open"], ROWS[-1]["ts_open"] + HOUR
# A market that trades each part of the cut hours on every date from Monday to Friday.
BY_CALENDAR = [{**ROWS[0], "ts_open": MONDAY + (24 * day + hour) * HOUR}
               for day in DAYS for hour in (*range(4), *range(8, 13), *range(18, 24))]


def tell(facts, hours):
    facts.write_text(json.dumps({"timezone": "UTC", "session": hours}), encoding="utf-8")


def over_history(programs, module, work):
    """The sentence and the line that it gives."""
    chart, facts = work / "history.csv", work / "facts.json"
    write_csv(chart, ROWS)
    ways = {"a report of its own": ("D",), "a file for the rows": ("60", "--report-sink", work / "rows.sink"),
            "a chosen range": ("60", "--report-policy", "selected-window/v1", "--fed-start-ms", START,
                               "--window-start-ms", START, "--window-end-ms", END, "--preroll-bars", 0)}
    said = set()
    for way, (frame, *options) in ways.items():
        hours = CUT
        for typed in (False, True):
            tell(facts, hours)
            for program in programs:
                result, _ = run([*program, "--so", module, "--ohlcv", chart, "--input-tf", "60", "--script-tf", frame,
                                 "--spill-dir", work, *options, "--syminfo", facts])
                report, place = json.loads(result.stdout), (program[-1], way, hours)
                found = [warning["args"] for warning in report["diagnostics"]["warnings"] if warning["code"] == CODE]
                days = report["diagnostics"]["script_bars_processed"] if frame == "D" else None
                if typed:
                    assert (found, "read_first" in report, CODE in result.stderr) == ([], False, False), (
                        place, found, result.stderr)
                    assert days in (None, len(DAYS)), (place, "bars of a day", days, "expected", len(DAYS))
                    continue
                assert len(found) == 1 and report.get("read_first") == [found[0]["hint"]], (
                    place, report.get("read_first"), found)
                names = list(report)
                assert names[names.index("read_first") + 1] == "summary", (place, names)
                hint, write = found[0]["hint"], found[0]["write"]
                screen = [line for line in result.stderr.splitlines() if line.startswith("warning: ")]
                assert len(screen) > 1 and screen[0] == f"warning: {CODE}: {hint} (session: {CUT}, write: {write})", (
                    place, screen)
                assert days != len(DAYS), (place, "the hours are cut and the days are right", days)
                said.add((hint, write))
            assert len(said) == 1, (way, said)
            hours = next(iter(said))[1]
    return said.pop()


def live(runner, program, module, work, hint, write):
    """The sentence stands at the start of a run. The history of a market with a night doesn't fit the cut hours, and a
    live run refuses it. By itself that refusal asks for days off, so the sentence stands ahead of it."""
    facts = work / "facts.json"
    for name, rows, hours, warned, refused in (
            ("starts", BY_CALENDAR, CUT, 1, 0), ("refused", ROWS, CUT, 1, 1), ("typed", ROWS, write, 0, 0)):
        tell(facts, hours)
        _, _, (_, options) = starts(runner, program, module, work, rows, "60", ledger=f"ledger-{name}", chart_tf="D")
        result, _ = run([program, *options, "--syminfo", facts], code=refused)
        lines = result.stderr.splitlines()
        assert [line for line in lines if CODE in line] == [
            f"pineforge-live: warning: {CODE}: {hint} (session: {hours}, write: {write})"] * warned, (name, lines)
        gaps = [at for at, line in enumerate(lines) if "in-session gap" in line]
        assert len(gaps) == refused and all(CODE in lines[at - 1] for at in gaps), (name, lines)


if __name__ == "__main__":
    batch, streamed, library, facts_library, planner = map(Path, sys.argv[1:])
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        folder = Path(directory)
        live(batch, streamed, facts_library, folder, *over_history(both_programs(batch, planner, folder), library, folder))
