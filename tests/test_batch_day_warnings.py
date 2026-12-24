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


def weekdays(count, *clocks, but=()):
    """These times on each of the first weekdays from Monday, 8 January 2024, but for some of them."""
    days = [day for day in range(count * 7 // 5 + 7) if day % 7 < 5][:count]
    return [MONDAY + timedelta(days=day, hours=clock // 100, minutes=clock % 100)
            for day in days if day not in but for clock in clocks]


def both(runner, module, work, stamps, frames, info, status=0, fails=False):
    """The screen and the report of each program for a chart with these bars."""
    chart, facts = work / "chart.csv", work / "facts.json"
    opens = [int(stamp.replace(tzinfo=NEW_YORK).timestamp() * 1000) for stamp in stamps]
    chart.write_text("timestamp,open,high,low,close,volume\n"
                     + "".join(f"{time},10,11,9,10,1\n" for time in opens), encoding="utf-8")
    facts.write_text(json.dumps(info), encoding="utf-8")
    env = {key: value for key, value in os.environ.items() if not key.startswith(("PINEFORGE_", "PF_", "TEST_"))}
    if fails:
        env["TEST_SCRIPT_ERROR"] = "1"  # the script stops itself on its last bar here
    answers = []
    for program in ([runner], [sys.executable, "-B", RUN_JSON]):
        result = subprocess.run(
            [*program, "--so", module, "--ohlcv", chart, "--input-tf", frames[0], "--script-tf", frames[1],
             "--spill-dir", work, "--syminfo", facts], capture_output=True, env=env)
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


def close(runner, module, work):
    """A share's daily bars at 16:00. The same bars at 09:30 are right, and the screen is silent."""
    said(both(runner, module, work, weekdays(6, 1600), ("D", "D"), SHARE),
         "days_stamped_at_a_close", "Stamp them at its opening", "session: 0930-1600")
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


def counted(runner, module, work):
    """Two days go on over a Wednesday without a bar. The bars are stamped with their dates."""
    said(both(runner, module, work, weekdays(10, 0, but=(2,)), ("D", "2D"), {**SHARE, "session": "1700-1700"}),
         "weekday_without_bars_counted", "name it in session_holidays",
         "days: 1, first_day: 2024-01-10, requested_tf: 2D")


def failed(runner, module, work):
    """A run that fails says only why, in its last line as before."""
    stamps = weekdays(8, 1600)
    said(both(runner, module, work, stamps, ("D", "D"), SHARE),
         "days_stamped_at_a_close", "Stamp them at its opening", "session: 0930-1600")
    for screen, report in both(runner, module, work, stamps, ("D", "D"), SHARE, status=1, fails=True):
        last = json.loads(report.splitlines()[-1])
        assert (last["code"], "the script ends here" in last["error"]) == ("strategy_runtime_error", True), report
        assert "warning" not in screen, screen


def lists(runner, module, work):
    """Both programs name the same warnings, and the engine raises each of them."""
    names = []
    for path, start, end in ((RUN_JSON, "_DAY_WARNINGS = ", "))"),
                             (ROOT / "runner" / "batch_report.cpp", "void say_day_warnings", "continue;")):
        text = path.read_text(encoding="utf-8")
        names.append(sorted(re.findall(r'"([a-z_]{8,})"', text[text.index(start):].split(end)[0])))
    assert names[0] == names[1] and len(names[0]) == 5, names


if __name__ == "__main__":
    case, program, library = sys.argv[1], *map(Path, sys.argv[2:])
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        {"close": close, "hours": hours, "counted": counted, "failed": failed, "lists": lists}[case](
            program, library, Path(directory))
