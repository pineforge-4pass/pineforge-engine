# SPDX-License-Identifier: Apache-2.0
"""Exercise the batch runner and a compiled strategy through their public interfaces."""
import csv
import ctypes
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

SCRIPTS = Path(__file__).resolve().parents[1] / "scripts"
START = 1704067200000
MINUTE = 60_000
END = START + 30 * MINUTE
HEADER = "timestamp,open,high,low,close,volume\n"
FEED = "--aux-security-feed"
FRAME = "--aux-security-input-tf"


def bar(stamp, price):
    return f'{stamp},{price},{price},{price},"{price}",1\n'


def invoke(command, expected):
    result = subprocess.run(command, capture_output=True)
    if result.returncode != expected:
        raise AssertionError(f"NOT COMPARED: expected exit {expected}, got {result.returncode}: "
                             f"{result.stdout!r} {result.stderr!r}")
    return result.stdout


def long_feed(command, older, newer):
    """14.4 MB of finer bars, and 8 MB for all files of the run: none of the bars may lie in one.
    The older library has no function that lends them. It copies them, and nobody says a word."""
    said = []
    for library in (older, newer):
        result = subprocess.run([command[0], "--so", library, *command[3:],
                                 "--work-file-limit", "8000000"], capture_output=True)
        assert result.returncode == 0, result
        said.append((json.loads(result.stdout)["trades"], result.stderr))
    assert said[0] == said[1], said
    lends = [hasattr(ctypes.CDLL(str(library)), "strategy_set_aux_security_feed_borrowed_v1")
             for library in (older, newer)]
    assert lends == [False, True], f"NOT COMPARED: {lends}"
    return said[0][0]


def compare_trades(work, module, chart, aux, report):
    sys.path.insert(0, str(SCRIPTS))
    from pf_release_run import report_trades_to_runstrategy_shape
    from run_strategy import write_engine_trades_csv

    (work / "inputs.json").write_text(json.dumps({
        "input_tf": "5", "script_tf": "5", "aux_security_ohlcv_csv": str(aux),
        "aux_security_input_tf": "1",
    }), encoding="utf-8")
    reference = work / "ctypes.csv"
    invoke([sys.executable, "-B", SCRIPTS / "run_strategy.py", work, "--runner", "ctypes",
            "--so-name", module, "--ohlcv", chart, "--no-trim-output", "-o", reference], 0)
    actual = work / "batch.csv"
    trades = report_trades_to_runstrategy_shape(report)
    with reference.open(newline="", encoding="utf-8") as src:
        sides = len(list(csv.reader(src))) - 1
    if not trades or sides != 2 * len(trades):
        raise AssertionError(f"NOT COMPARED: batch trades={len(trades)}, ctypes trade sides={sides}")
    write_engine_trades_csv(trades, actual)
    left, right = actual.read_bytes(), reference.read_bytes()
    if left != right:
        raise AssertionError(f"batch={left!r}, ctypes={right!r}")


def run(case, runner, module, missing, work):
    chart, aux = work / "chart.csv", work / "aux.csv"
    chart.write_text(HEADER + "".join(bar(START + i * 5 * MINUTE, 100 + i)
                                     for i in range(2 if case == "cut" else 6)), encoding="utf-8")
    rows = [bar(START + i * MINUTE, 7) for i in range(300_000 if case == "long" else 30)]
    if case == "rejected":
        rows.append(rows[-1])
    if case == "cut":  # ten minutes for the two chart bars, and two that no bar reads
        rows = [bar(START + i * MINUTE, i + 1) for i in range(12)]
    aux.write_text(HEADER + "".join(rows), encoding="utf-8-sig")
    command = [runner, "--so", missing if case == "missing" else module,
               "--ohlcv", chart, "--input-tf", "5", "--script-tf", "5", "--spill-dir", work]
    pair_errors = {
        "pair": [[FEED, aux], [FRAME, "1"]],
        "dangling": [[FEED]],
        "empty": [[FEED, aux, FRAME, ""]],
    }
    if case in pair_errors:
        for args in pair_errors[case]:
            # expectation corrected: 1 -> 2, because incomplete options are usage errors.
            failure = json.loads(invoke(command + args, 2))
            assert failure["code"] == "run_request_invalid", failure
            assert FEED in failure["error"] and FRAME in failure["error"], failure
        return
    bad_frames = {
        "tf_word": "abc",
        "tf_negative": "-1",
        "tf_range": "35791395",  # First minute count above the signed 32-bit seconds limit.
    }
    if case in bad_frames:
        failure = json.loads(invoke(command + [FEED, aux, FRAME, bad_frames[case]], 2))
        assert failure["code"] == "run_request_invalid", failure
        assert FRAME in failure["error"], failure
        return
    command.extend([FEED, aux, FRAME, "1"])
    if case == "missing":
        failure = json.loads(invoke(command, 1))
        assert failure["code"] == "strategy_library_incompatible", failure
        assert "strategy_set_aux_security_feed" in failure["error"], failure
    elif case == "rejected":
        failure = json.loads(invoke(command, 1))
        assert failure["code"] == "security_feed_refused", failure
        assert failure["args"]["reason"] == "aux_feed_order", failure
        assert "timestamps must be strictly increasing" in failure["error"], failure
    elif case == "cut":
        # docs/pages/public-contract.md: the last bar of a range "is whole". Here it opens at 00:05
        # and the range ends at 00:07. The bar buys, at its close of 101, as many as the price of
        # the last minute that it reads. That is minute 00:09 with the price 10.
        os.environ["TEST_FILL_ON_CLOSE"] = "1"
        window = ["--report-policy", "selected-window/v1", "--window-start-ms", str(START),
                  "--fed-start-ms", str(START), "--window-end-ms", str(START + 7 * MINUTE),
                  "--preroll-bars", "0"]
        # expectation corrected: a refusal -> the run, because the range takes the whole file.
        for options in ([], window):
            trades = json.loads(invoke(command + options, 0))["trades"]
            assert [(t["qty"], t["entry_price"], t["open_at_end"]) for t in trades] == [(10, 101, True)], (
                options, trades)
    elif case in ("read", "long"):
        trades = (long_feed(command, module, missing) if case == "long"
                  else json.loads(invoke(command, 0))["trades"])
        assert [(t["qty"], t["entry_price"], t["exit_price"]) for t in trades] == [(7, 102, 104)], trades
    elif case == "ctypes":
        compare_trades(work, module, chart, aux, json.loads(invoke(command, 0)))
    else:
        raise ValueError(case)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
