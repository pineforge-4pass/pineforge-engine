# SPDX-License-Identifier: Apache-2.0
"""A run that no file gave a price step says so when its chart has prices between steps of 0.01."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from test_batch_aux_security import HEADER, MINUTE, START

ROOT = Path(__file__).resolve().parents[1]
RUN_JSON = ROOT / "docker" / "run_json.py"
ON_A_STEP = ("1.08", "1.09", "1.07", "1.08")  # open, high, low, close
# The first price between two steps is the high of the second bar.
FIVE_DECIMALS = [ON_A_STEP, ("1.08", "1.08435", "1.07", "1.08"), ("1.08123", "1.09", "1.07", "1.08"),
                 ON_A_STEP, ON_A_STEP, ON_A_STEP]


def sentence(price, step):
    return (f"No price step was given, so this run counts in steps of 0.01. The price {price} lies "
            "between two steps, and fills are rounded. Name the step in the file for "
            f'PINEFORGE_SYMINFO, for example {{"mintick": {step}}}.\n')


def note(price, bar):
    return {"price_step": 0.01, "price": price, "time_ms": START + bar * MINUTE}


def both(runner, module, work, rows, info=None, extra=()):
    """The screen and the report of each program for a chart of these bars."""
    chart = work / "chart.csv"
    chart.write_text(HEADER + "".join(f"{START + i * MINUTE},{','.join(row)},1\n"
                                      for i, row in enumerate(rows)), encoding="utf-8")
    options = ["--so", module, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1",
               "--spill-dir", work, *extra]
    if info is not None:
        path = work / "syminfo.json"
        path.write_text(json.dumps(info), encoding="utf-8")
        options += ["--syminfo", path]
    env = {key: value for key, value in os.environ.items()
           if not key.startswith(("PINEFORGE_", "PF_"))}
    answers = []
    for host in ([runner], [sys.executable, "-B", RUN_JSON]):
        result = subprocess.run([*host, *options], capture_output=True, env=env)
        assert result.returncode == 0, (host, result.returncode, result.stdout[-2000:],
                                        result.stderr[-2000:])
        answers.append((result.stderr.decode(), result.stdout))
    return answers


def said(answers, expected_sentence, expected_note):
    for screen, report in answers:
        assert screen.count(expected_sentence) == 1, screen
        assert json.loads(report)["diagnostics"].get("price_step_not_given") == expected_note, report[:2000]


def silent(answers):
    for screen, report in answers:
        assert "price step" not in screen, screen
        assert b"price_step" not in report, report[:2000]


def odd(runner, module, work):
    for extra in ((), ("--bench", "--warmup", "1", "--repeats", "2")):
        said(both(runner, module, work, FIVE_DECIMALS, extra=extra),
             sentence("1.08435", "0.00001"), note(1.08435, 1))


def small(runner, module, work):
    """A price under 0.0001 is written out in full."""
    rows = [ON_A_STEP, ("1.08", "1.09", "0.00001234", "1.08"), ON_A_STEP]
    said(both(runner, module, work, rows), sentence("0.00001234", "0.00000001"), note(0.00001234, 1))


def later(runner, module, work):
    """Only the first 1,000 bars are looked at."""
    off = ("1.08", "1.085", "1.07", "1.08")
    said(both(runner, module, work, [ON_A_STEP] * 999 + [off]), sentence("1.085", "0.001"), note(1.085, 999))
    silent(both(runner, module, work, [ON_A_STEP] * 1000 + [off]))


def named(runner, module, work):
    """A step from the file, right or wrong, or a table of steps."""
    for info in ({"mintick": 0.00001}, {"mintick": 0.5}, {"variable_tick_size": "0.00001 10 0.0001"}):
        silent(both(runner, module, work, FIVE_DECIMALS, info))


def two(runner, module, work):
    """Prices on the steps: the report is that of the run that names the step, byte for byte, but
    for one word: the warning on the symbol counts the step among what nobody gave."""
    plain = both(runner, module, work, [ON_A_STEP] * 6)
    silent(plain)
    elapsed, not_given = rb'"elapsed_seconds":[^,]*,', b'"mintick":0.01,'
    for (_, report), (_, other) in zip(plain, both(runner, module, work, [ON_A_STEP] * 6, {"mintick": 0.01})):
        assert report.count(not_given) == 1 and not_given not in other, (report[:2000], other[:2000])
        report = report.replace(not_given, b"")
        assert re.sub(elapsed, b"", report) == re.sub(elapsed, b"", other), (report[:2000], other[:2000])


def native(runner, module, work):
    """A native module sets its own step and is told nothing."""
    silent(both(runner, module, work, FIVE_DECIMALS))


def default(runner, module, work):
    """The step the note names is the engine's own default."""
    header = (ROOT / "include" / "pineforge" / "engine.hpp").read_text(encoding="utf-8")
    step = re.search(r"struct SymInfo \{.*?\bdouble mintick = ([0-9.]+);", header, re.S)
    assert step and float(step[1]) == note(1, 0)["price_step"], step and step[1]


if __name__ == "__main__":
    case, runner, module = sys.argv[1], *map(Path, sys.argv[2:])
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        {"odd": odd, "small": small, "later": later, "named": named, "two": two,
         "native": native, "default": default}[case](runner, module, Path(directory))
