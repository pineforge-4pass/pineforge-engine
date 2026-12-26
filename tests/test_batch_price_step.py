# SPDX-License-Identifier: Apache-2.0
"""A run says so when its chart has prices between two price steps: between steps of 0.01 where no file gave one, and
between those that a file gave where such a step is more than a thousandth of the price."""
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


def flat(*prices):
    """A bar for each of these prices, which it keeps from its opening to its close."""
    return [(price,) * 4 for price in prices]


def sentence(price, step):
    return (f"No price step was given, so this run counts in steps of 0.01. The price {price} lies "
            "between two steps, and fills are rounded. Name the step in the file for "
            f'PINEFORGE_SYMINFO, for example {{"mintick": {step}}}.\n')


def note(price, bar, step=0.01):
    return {"price_step": step, "price": price, "time_ms": START + bar * MINUTE}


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


def said(answers, expected_sentence, expected_note, key="price_step_not_given"):
    for screen, report in answers:
        assert screen.count(expected_sentence) == 1, screen
        told = json.loads(report)["diagnostics"]
        assert {name: told[name] for name in told if "price_step" in name} == {key: expected_note}, report[:2000]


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
    """A step from the file, or a table of steps, on which the prices lie or which is fine enough for them."""
    for rows, info in (
            (FIVE_DECIMALS, {"mintick": 0.00001}),
            (FIVE_DECIMALS, {"variable_tick_size": "0.00001 10 0.0001"}),
            (flat("0.000010013", "0.000010024"), {"mintick": 0.000000001}),
            # The prices of a share that are adjusted for dividends. The second one is just above a thousand steps.
            (flat("153.2371", "10.0001"), {"mintick": 0.01}),
            # A file of four-byte numbers has this for 5.31.
            (flat("5.309999942779541", "5.31"), {"mintick": 0.01})):
        silent(both(runner, module, work, rows, info))


def coarse(runner, module, work):
    """A step from the file that is more than a thousandth of a price between two steps, however the file names it."""
    one = "one in the file for PINEFORGE_SYMINFO, for example "
    table = "ones in the file for PINEFORGE_SYMINFO, in variable_tick_size"
    for info, rows, step, price, bar, advice in (
            # expectation corrected: silent -> this sentence, because a step from the file can be too coarse for the
            # prices as well (docs/pages/report-schema.md, "/diagnostics/price_step_too_coarse").
            ({"mintick": 0.5}, FIVE_DECIMALS, "0.5", "1.08", 0, one + '{"mintick": 0.01}'),
            # The step of a coin of a hundred dollars, for coins of 0.02 and of 0.00001.
            ({"mintick": 0.01}, flat("0.02", "0.020026"), "0.01", "0.020026", 1, one + '{"mintick": 0.000001}'),
            ({"mintick": 0.01}, flat("0.000010013", "0.000010024"), "0.01", "0.000010013", 0,
             one + '{"mintick": 0.000000001}'),
            # Just below a thousand steps, and in whole numbers.
            ({"mintick": 0.01}, flat("10.0001", "9.9999"), "0.01", "9.9999", 1, one + '{"mintick": 0.0001}'),
            ({"mintick": 5}, flat("5", "7"), "5", "7", 1, one + '{"mintick": 1}'),
            # The two counts go before the step, and they count in the table of further numbers, too.
            ({"mintick": 0.000001, "pricescale": 100, "minmove": 5}, flat("0.05", "0.020026"), "0.05", "0.020026", 1,
             one + '{"pricescale": 1000000, "minmove": 1}'),
            ({"syminfo_metadata": {"pricescale": 100, "minmove": 1}}, flat("1.08", "1.085"), "0.01", "1.085", 1,
             one + '{"pricescale": 1000, "minmove": 1}'),
            # A table of steps, with a coarse one for low prices. A price at a limit has the step above it.
            ({"variable_tick_size": "0.01 10 0.05"}, flat("0.02", "0.020026"), "0.01", "0.020026", 1, table),
            ({"variable_tick_size": "0.01 10 0.05"}, flat("9.99", "10", "12.03"), "0.05", "12.03", 2, table)):
        said(both(runner, module, work, rows, info),
             f"The price step was given as {step}. The price {price} lies between two steps, and fills are rounded. "
             f"If that is not the market's own step, name the right {advice}.\n",
             note(float(price), bar, float(step)), "price_step_too_coarse")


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
        {"odd": odd, "small": small, "later": later, "named": named, "coarse": coarse, "two": two,
         "native": native, "default": default}[case](runner, module, Path(directory))
