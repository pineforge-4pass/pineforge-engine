# SPDX-License-Identifier: Apache-2.0
"""What the engine says of the price step (tests/test_price_step_words.cpp has its rules) stands on the screen of
pineforge-run and of docker/run_json.py, and in their reports."""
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
# Of these 24 prices 19 lie between two steps. The first one is the high of the second bar.
FIVE_DECIMALS = [ON_A_STEP, ("1.08", "1.08435", "1.07112", "1.08123"), ("1.08123", "1.08957", "1.07004", "1.08261"),
                 ("1.08261", "1.09111", "1.07448", "1.08309"), ("1.08309", "1.08888", "1.07771", "1.08402"),
                 ("1.08402", "1.09052", "1.08017", "1.08733")]
FILE = " in the symbol's file (--syminfo, or PINEFORGE_SYMINFO)"
NOBODY = "No price step was given, so this run counts in steps of 0.01, and so do loss=, profit=, slippage and syminfo.mintick."
ADJUSTED = (" Prices adjusted for splits or dividends lie between steps as well: then the market's own step is right, "
            "for shares mostly 0.01.")


def flat(*prices):
    """A bar for each of these prices, which it keeps from its opening to its close."""
    return [(price,) * 4 for price in prices]


def multiple(step, place=FILE):
    return (f" Every newer price is a multiple of {step}: if that is your market's own step, name it{place}: "
            f'{{"mintick": {step}}}.')


def between(share, price):
    return f" More than {share} of the newest prices lie between two steps, such as {price}, and fills are rounded."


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


def said(answers, code, words, step=0.01, multiple_of=None, price=None, bar=None):
    """Once on the screen, in the engine's words, and among the warnings of the report. Where prices lie between two
    steps, the first of them stands under the code itself, too, as in 2.0."""
    found = {"price_step": step}
    if multiple_of:
        found["multiple_of"] = multiple_of
    if price:
        found.update(price=price, time_ms=START + bar * MINUTE)
    for screen, report in answers:
        assert screen.count(f"warning: {code}: {words}\n") == 1 and screen.count("price_step") == 1, screen
        told = json.loads(report)["diagnostics"]
        assert [one for one in told["warnings"] if "price_step" in one["code"]] == [
            {"code": code, "args": {"found": found, "hint": words}}], told
        first = {"price_step": step, "price": price, "time_ms": START + bar * MINUTE} if price else None
        assert {name: told[name] for name in told if "price_step" in name} == ({code: first} if first else {}), told


def silent(answers):
    for screen, report in answers:
        assert "price step" not in screen and "price_step" not in screen, screen
        assert b"price_step" not in report, report[:2000]


def finer(runner, module, work):
    """The market's step is finer than the 0.01 that nobody has named."""
    words = NOBODY + between("a third", "1.08435") + multiple("0.00001") + " If it is 0.01, name that, and this line goes away."
    for extra in ((), ("--bench", "--warmup", "1", "--repeats", "2")):
        said(both(runner, module, work, FIVE_DECIMALS, extra=extra), "price_step_not_given", words,
             multiple_of=0.00001, price=1.08435, bar=1)


def coarser(runner, module, work):
    """It is coarser: no price lies between two steps, so nothing stands under the code itself."""
    rows = flat("23451", "23467", "23440", "23458", "23443") * 6
    said(both(runner, module, work, rows), "price_step_not_given", NOBODY + multiple("1"), multiple_of=1)


def table(runner, module, work):
    """A table of steps names none for a script."""
    said(both(runner, module, work, flat("1235", "1240", "1225", "1230", "1255") * 6,
              {"variable_tick_size": "0.01 10 0.05 50 0.1 100 0.5 500 1 1000 5"}), "price_step_not_given",
         "variable_tick_size gives a script no step, since it has one for all prices, today's: this run counts in steps of "
         "0.01, and so do loss=, profit=, slippage and syminfo.mintick." + multiple("5", " beside the table"), multiple_of=5)


def named(runner, module, work):
    """A step from the file that is too coarse for the prices, however the file names it, and one that isn't."""
    counts = FILE + ", in the place of pricescale and minmove"
    for info, step, place in (({"mintick": 0.01}, "0.01", FILE), ({"mintick": 0.5}, "0.5", FILE),
                              ({"mintick": 0.000001, "pricescale": 100, "minmove": 1}, "0.01", counts),
                              ({"syminfo_metadata": {"pricescale": 100, "minmove": 1}}, "0.01", counts)):
        first, bar = ("1.08", 0) if step == "0.5" else ("1.08435", 1)
        said(both(runner, module, work, FIVE_DECIMALS, info), "price_step_too_coarse",
             f"The price step was given as {step}." + between("two thirds", first) + multiple("0.00001", place) + ADJUSTED,
             float(step), 0.00001, float(first), bar)
    # Adjusted for dividends the prices lie on no step at all.
    said(both(runner, module, work, flat("153.237118", "153.901243", "152.775537"), {"mintick": 0.01}),
         "price_step_too_coarse", "The price step was given as 0.01." + between("two thirds", "153.237118")
         + " If it is not your market's own step, name that one" + FILE + "." + ADJUSTED, price=153.237118, bar=0)
    silent(both(runner, module, work, FIVE_DECIMALS, {"mintick": 0.00001}))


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


if __name__ == "__main__":
    case, runner, module = sys.argv[1], *map(Path, sys.argv[2:])
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        {"finer": finer, "coarser": coarser, "table": table, "named": named, "two": two,
         "native": native}[case](runner, module, Path(directory))
