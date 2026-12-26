# SPDX-License-Identifier: Apache-2.0
"""A run says so when more than two thirds of the prices of its last 250 bars lie between two price steps: between
steps of 0.01 where no file gave one, and else between those that the file gave."""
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


def flat(*prices):
    """A bar for each of these prices, which it keeps from its opening to its close."""
    return [(price,) * 4 for price in prices]


def sentence(price, step):
    return ("No price step was given, so this run counts in steps of 0.01. More than two thirds of the newest prices "
            f"lie between two steps, such as {price}, and fills are rounded. Name the step in the file for "
            f'PINEFORGE_SYMINFO, for example {{"mintick": {step}}}.\n')


def coarse_sentence(price, step, advice):
    return (f"The price step was given as {step}. More than two thirds of the newest prices lie between two steps, "
            f"such as {price}, and fills are rounded. If that is not the market's own step, name the right {advice}. "
            "Prices adjusted for splits or dividends lie between steps as well; then the step is right.\n")


ONE = "one in the file for PINEFORGE_SYMINFO, for example "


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
    rows = [ON_A_STEP] + [("0.00001234", "1.085", "0.00001234", "0.000013")] * 3
    said(both(runner, module, work, rows), sentence("0.00001234", "0.00000001"), note(0.00001234, 1))


def newest(runner, module, work):
    """Only the last 250 bars are looked at. Of their 1,000 prices more than 666 have to lie between two steps."""
    off = flat("1.085")
    # expectation corrected: of the first 1,000 bars any one -> more than two thirds of the last 250, because a step
    # that is too coarse shows in nearly every price, and in the newest bars.
    said(both(runner, module, work, [ON_A_STEP] * 900 + off * 167), sentence("1.085", "0.001"), note(1.085, 900))
    silent(both(runner, module, work, [ON_A_STEP] * 900 + off * 166))
    # Of these 167 bars the first one is the 251st from the end, and then the 250th.
    silent(both(runner, module, work, [ON_A_STEP] * 700 + off * 167 + [ON_A_STEP] * 84))
    said(both(runner, module, work, [ON_A_STEP] * 700 + off * 167 + [ON_A_STEP] * 83),
         sentence("1.085", "0.001"), note(1.085, 700))


def adjusted(runner, module, work):
    """The older bars of a share are adjusted for a split, and the newer ones are on its step."""
    rows = flat("0.128348", "0.129103", "0.127581") * 300 + [ON_A_STEP] * 250
    for info in (None, {"mintick": 0.01}):
        silent(both(runner, module, work, rows, info))


def share(runner, module, work):
    """A share at 9.90 that trades at half a cent in half of its prices: its step of a cent is right."""
    rows = [("9.90", "9.91", "9.895", "9.905"), ("9.905", "9.915", "9.89", "9.90")] * 20
    for info in (None, {"mintick": 0.01}, {"variable_tick_size": "0.0001 1 0.01"}):
        silent(both(runner, module, work, rows, info))


def twenty(runner, module, work):
    """A short file counts by its own bars: of 80 prices 54 are more than two thirds, and 53 are not."""
    rows = flat("1.085") * 13 + [ON_A_STEP] * 6
    silent(both(runner, module, work, rows + [("1.08", "1.09", "1.07", "1.0815")]))
    said(both(runner, module, work, rows + [("1.08", "1.09", "1.0715", "1.0815")]), sentence("1.085", "0.001"),
         note(1.085, 0))
    said(both(runner, module, work, flat("1.085") * 20, {"mintick": 0.01}),
         coarse_sentence("1.085", "0.01", ONE + '{"mintick": 0.001}'), note(1.085, 0), "price_step_too_coarse")


def named(runner, module, work):
    """A step from the file, or a table of steps, on which the prices lie, or on which half of them do."""
    for rows, info in (
            (FIVE_DECIMALS, {"mintick": 0.00001}),
            (FIVE_DECIMALS, {"variable_tick_size": "0.00001 10 0.0001"}),
            (flat("0.000010013", "0.000010024"), {"mintick": 0.000000001}),
            # A step twice as large as the market's isn't noticed: every second price lies on it.
            (flat("4.10", "4.15", "4.20", "4.25") * 5, {"mintick": 0.1}),
            # A file of four-byte numbers has these for 5.31 and 5.32.
            (flat("5.309999942779541", "5.320000171661377"), {"mintick": 0.01}),
            # expectation corrected: a sentence -> silent, because such prices are on their steps without a file, too.
            (flat("5.309999942779541", "5.320000171661377"), None)):
        silent(both(runner, module, work, rows, info))


def coarse(runner, module, work):
    """A step from the file that is too coarse for the prices, however the file names it."""
    table = "ones in the file for PINEFORGE_SYMINFO, in variable_tick_size"
    coin = flat("0.02", "0.020026", "0.020031", "0.020044")
    for info, rows, step, price, bar, advice in (
            ({"mintick": 0.5}, FIVE_DECIMALS, "0.5", "1.08", 0, ONE + '{"mintick": 0.01}'),
            # The step of a coin of a hundred dollars, for coins of 0.02 and of 0.00001.
            ({"mintick": 0.01}, flat("0.0234", "0.0235", "0.0231"), "0.01", "0.0234", 0, ONE + '{"mintick": 0.0001}'),
            ({"mintick": 0.01}, coin, "0.01", "0.020026", 1, ONE + '{"mintick": 0.000001}'),
            ({"mintick": 0.01}, flat("0.000010013", "0.000010024"), "0.01", "0.000010013", 0,
             ONE + '{"mintick": 0.000000001}'),
            # A step ten times as large as the market's: nine of ten prices lie between two of them.
            ({"mintick": 0.1}, flat(*(f"4.2{digit}" for digit in range(10))), "0.1", "4.21", 1,
             ONE + '{"mintick": 0.01}'),
            # expectation corrected: silent -> this sentence, because the size of the step doesn't count any more.
            # These prices of a share are adjusted for dividends, and the last words say what is right then.
            ({"mintick": 0.01}, flat("153.2371", "153.9012", "152.7755"), "0.01", "153.2371", 0,
             ONE + '{"mintick": 0.0001}'),
            # In whole numbers.
            ({"mintick": 5}, flat("5", "7", "8", "9"), "5", "7", 1, ONE + '{"mintick": 1}'),
            # The two counts go before the step, and they count in the table of further numbers, too.
            ({"mintick": 0.000001, "pricescale": 100, "minmove": 5}, flat("0.05") + coin[1:], "0.05", "0.020026", 1,
             ONE + '{"pricescale": 1000000, "minmove": 1}'),
            ({"syminfo_metadata": {"pricescale": 100, "minmove": 1}}, flat("1.08", "1.085", "1.081", "1.083"), "0.01",
             "1.085", 1, ONE + '{"pricescale": 1000, "minmove": 1}'),
            # A table of steps, with a coarse one for low prices. A price at a limit has the step above it.
            ({"variable_tick_size": "0.01 10 0.05"}, coin, "0.01", "0.020026", 1, table),
            ({"variable_tick_size": "0.01 10 0.05"}, flat("9.99", "10", "12.03", "12.04", "12.06", "12.07", "12.08"),
             "0.05", "12.03", 2, table)):
        said(both(runner, module, work, rows, info), coarse_sentence(price, step, advice),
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
        {"odd": odd, "small": small, "newest": newest, "adjusted": adjusted, "share": share, "twenty": twenty,
         "named": named, "coarse": coarse, "two": two, "native": native,
         "default": default}[case](runner, module, Path(directory))
