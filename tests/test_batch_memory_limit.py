# SPDX-License-Identifier: Apache-2.0
"""The batch runner's memory limit, count and list options, against docker/run_json.py's answers."""
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from test_batch_aux_security import END, FEED, FRAME, HEADER, MINUTE, START, bar

RUN_JSON = Path(__file__).resolve().parents[1] / "docker" / "run_json.py"
FLAG = "--memory-limit"
VARIABLE = "PINEFORGE_MEMORY_LIMIT_BYTES"
# The number docs/pages/memory-management.md gives its readers.
# expectation corrected: 437,888 -> 437,664, because the numbers of requests need no store any more.
SMALLEST = 437_664
BELOW = SMALLEST - 1
# expectation corrected: setting_rejected -> this line, and a run with the smallest total, because
# docs/pages/memory-management.md now says that the programs take it in the place of a smaller one.
SAID = (f": the memory limit of {BELOW} bytes for the engine's stores is below the smallest one; "
        f"they get {SMALLEST} bytes\n").encode()
USAGE = ("run_request_invalid", {"option": "arguments"})
FIXED_CLOCK = {"PF_BATCH_CLOCK": "wall 10 wall 11"}
# Each count option: the entrypoint's variable and the smallest count that a run uses.
COUNTS = {"magnifier_samples": ("PINEFORGE_MAGNIFIER_SAMPLES", 2),
          "warmup": ("PINEFORGE_WARMUP", 0), "repeats": ("PINEFORGE_REPEATS", 1)}


def ended(command, expected, limit=None, extra=(), given=None):
    """How a run ended. `expected`: its exit code, or None for any. `given`: what stands in its input."""
    env = {key: value for key, value in os.environ.items()
           if not key.startswith(("PINEFORGE_", "PF_"))}
    env.update(extra)
    if limit is not None:
        env[VARIABLE] = str(limit)
    result = subprocess.run(command, capture_output=True, env=env, input=given)
    if expected is not None and result.returncode != expected:
        raise AssertionError(f"NOT COMPARED: expected exit {expected}, got {result.returncode} "
                             f"with {VARIABLE}={limit!r}: {command[1:]} "
                             f"{result.stdout[:2000]!r} {result.stderr[-2000:]!r}")
    return result


def launch(command, expected, limit=None, extra=()):
    return ended(command, expected, limit, extra).stdout


def too_small(command, limit=None, expected=0, extra=FIXED_CLOCK):
    """The output of a run whose total is below the smallest one. It says once what the stores get."""
    result = ended(command, expected, limit, extra)
    assert result.stderr.count(SAID) == 1, (command, limit, result.stderr[-2000:])
    assert b"value_below_minimum" not in result.stdout, result.stdout[:2000]
    return result.stdout


def report(command, limit=None):
    """The whole report; the fixed clock leaves no time of day in it."""
    return launch(command, 0, limit, FIXED_CLOCK)


def refused(hosts, request, status, expected, limit=None):
    for host in hosts:
        failure = json.loads(launch(host + request, status, limit))
        assert (failure["code"], failure["args"]) == expected, (host, request, limit, failure)


def run_paths(module, work, spill):
    """Every kind of run the command line can start."""
    inventory = work / "inventory.json"
    inventory.write_text(json.dumps({
        "schema": "pineforge-request-feed-inventory/v1", "source_sha256": "0" * 64,
        "artifact_sha256": hashlib.sha256(module.read_bytes()).hexdigest(),
        "primary_chart_timeframe": "5", "entries": [{"kind": "token", "timeframe": "1"}],
    }), encoding="utf-8")
    return [
        spill,
        spill + ["--bench", "--warmup", "1", "--repeats", "1"],
        spill + ["--report-replay"],
        spill + ["--report-sink", work / "report.sink"],
        spill + ["--metrics-only=auto"],
        ["--profile", "jailed"],
        spill + ["--report-policy", "selected-window/v1", "--request-feed-inventory", inventory,
                 "--window-start-ms", str(START), "--fed-start-ms", str(START),
                 "--window-end-ms", str(END), "--preroll-bars", "0"],
    ]


def through_entrypoint(runner, module, chart, aux, work):
    from test_compile_inventory_pipeline import Box, RUNNER_LOG, put_cpp, run_entrypoint

    # The compiler stub emits a placeholder. Use the built module and leave the
    # entrypoint's other arguments and its environment as they are.
    box = Box(work / "box", runner_script=RUNNER_LOG + """
runner = os.environ["TEST_PINEFORGE_RUN"]
argv[argv.index("--so") + 1] = os.environ["TEST_STRATEGY_SO"]
os.execv(runner, [runner, *argv])
""")
    put_cpp(box)
    (box.indir / "ohlcv.csv").write_bytes(chart.read_bytes())

    def start(expected, limit=None, settings=FIXED_CLOCK):
        extra = {"TEST_PINEFORGE_RUN": str(runner), "TEST_STRATEGY_SO": str(module),
                 "PINEFORGE_INPUT_TF": "5", "PINEFORGE_SCRIPT_TF": "5",
                 "PINEFORGE_AUX_SECURITY_FEED": str(aux), "PINEFORGE_AUX_SECURITY_INPUT_TF": "1",
                 **settings}
        if limit is not None:
            extra[VARIABLE] = str(limit)
        result = run_entrypoint(box, extra)
        assert result.returncode == expected, (
            f"NOT COMPARED: expected entrypoint exit {expected}, got {result.returncode} "
            f"with {VARIABLE}={limit!r}, {settings}: "
            f"{result.stdout[:2000]!r} {result.stderr[-2000:]!r}")
        return result.stdout

    return start


def counts(output):
    timing = json.loads(output)["diagnostics"]["timing"]
    assert len(timing["samples_ns"]) == timing["repeats"], timing
    return {"magnifier_samples": timing["magnifier"]["samples"],
            "warmup": timing["warmup"], "repeats": timing["repeats"]}


def count(option, hosts, request, start):
    """One count by flag in both programs, and by its variable through the entrypoint."""
    flag, (variable, smallest) = "--" + option.replace("_", "-"), COUNTS[option]
    request = request + ["--bench", "--warmup", "1", "--repeats", "1"]
    settings = {"PINEFORGE_BENCH": "1", "PINEFORGE_WARMUP": "1", "PINEFORGE_REPEATS": "1"}
    for text, used in (("12", 12), ("0", smallest)):
        wanted = {"magnifier_samples": 4, "warmup": 1, "repeats": 1, option: used}
        for host in hosts:
            assert counts(launch(host + request + [flag, text], 0)) == wanted, (host, text)
        assert counts(start(0, settings={**settings, variable: text})) == wanted, text
    refusal = ("run_request_invalid", {"option": option})
    for text in ("12x", "abc"):
        refused(hosts, request + [flag, text], 2, refusal)
        failure = json.loads(start(4, settings={**settings, variable: text}))
        assert (failure["code"], failure["args"]) == refusal, (text, failure)
    refused(hosts, request + [flag], 2, refusal)


def magnifier(given, hosts, request, start):
    """One spelling of the switch, for a script that declares the magnifier."""
    declares = {"TEST_DECLARES_MAGNIFIER": "1"}
    request = request + ["--bench", "--warmup", "0", "--repeats", "1", "--magnifier-volume-weighted"]
    settings = {**declares, "PINEFORGE_BENCH": "1", "PINEFORGE_WARMUP": "0",
                "PINEFORGE_REPEATS": "1", "PINEFORGE_MAGNIFIER_VOLUME_WEIGHTED": "1"}
    for text in given:
        flag = [] if text is None else ["--bar-magnifier", text]
        variable = {} if text is None else {"PINEFORGE_BAR_MAGNIFIER": text}
        outputs = [launch(host + request + flag, 0, extra=declares) for host in hosts]
        outputs.append(start(0, settings={**settings, **variable}))
        # "Unset or empty follows the script": only an explicit false turns it off.
        on = text != "false"
        for output in outputs:
            document = json.loads(output)
            runtime, diagnostics = document["applied_runtime"], document["diagnostics"]
            assert (runtime["bar_magnifier"], runtime["magnifier_volume_weighted"],
                    diagnostics["bar_magnifier_enabled"],
                    diagnostics["timing"]["magnifier"]["enabled"],
                    diagnostics["throughput"]["magnifier_mode"]) == (
                        on, on, on, on, "with_magnifier" if on else "no_magnifier"), (text, output)


def lists(kind, hosts, request, without_setter, start):
    """Where one kind of a script's lists ends: by flag in both programs, and by its variable
    through the entrypoint. No number leaves the script's default, and 0 takes it away."""
    flag, variable = "--limit-" + kind.replace("_", "-"), "PINEFORGE_LIMIT_" + kind.upper()
    # The number given, the size of the list and the number at which it stops.
    rows = [(None, 4, None), (0, 4, None), (3, 3, None), (3, 4, 3)]
    # The defaults of docs/pages/memory-management.md. That of a map is in
    # tests/cr559_cli_pair.sh, because so many pairs take a while.
    if kind != "map_pairs":
        rows += [(None, 100_001, 100_000), (0, 100_001, None)]
    for number, size, end in rows:
        grow = {"TEST_LIST": kind, "TEST_LIST_SIZE": str(size)}
        by_flag, by_variable = ([], {}) if number is None else (
            [flag, str(number)], {variable: str(number)})
        failed = end is not None
        outputs = [launch(host + request + by_flag, int(failed), extra=grow) for host in hosts]
        outputs.append(start(4 if failed else 0, settings={**grow, **by_variable}))
        for output in outputs:
            document = json.loads(output)
            if failed:
                stop = ("pine_map_capacity_exceeded", {
                    "code": "RE10070", "maxSize": end, "currSize": end + 1, "bar_index": 1,
                }) if kind == "map_pairs" else ("pine_runtime_limit", {"limit": kind, "max": end})
                assert (document["code"], document["args"]) == stop, (number, size, document)
                continue
            assert document["trades"], "NOT COMPARED: the run made no trade"
            # The report names a bound only when it isn't the default.
            named = None if number is None else {kind: number}
            for part in ("applied_runtime", "diagnostics"):
                assert document[part].get("list_limits") == named, (number, part, document[part])
    if kind == "map_pairs":
        # A library without the setter has no end for maps, so a 0 asks nothing of it.
        for host in hosts:
            launch(host + without_setter + [flag, "0"], 0)


def entrypoint(start):
    unlimited = start(0)
    assert json.loads(unlimited)["trades"], "NOT COMPARED: the run made no trade"
    for limit in (SMALLEST, BELOW):
        assert start(0, limit) == unlimited, limit
    failure = json.loads(start(4, "64M"))
    assert (failure["code"], failure["args"]) == USAGE, failure


def run(case, runner, module, missing, work):
    # The report row outgrows the smallest windows; the others only need a run.
    bars = 2000 if case == "report" else 6
    chart, aux = work / "chart.csv", work / "aux.csv"
    chart.write_text(HEADER + "".join(bar(START + i * 5 * MINUTE, 100 + i)
                                      for i in range(bars)), encoding="utf-8")
    aux.write_text(HEADER + "".join(bar(START + i * MINUTE, 7)
                                    for i in range(5 * bars)), encoding="utf-8")
    spill = ["--spill-dir", work]
    frames = ["--ohlcv", chart, "--input-tf", "5", "--script-tf", "5"]
    base = ["--so", module, *frames, FEED, aux, FRAME, "1"]
    request = base + spill
    without_setter = ["--so", missing, *frames, *spill]
    both = [[runner], [sys.executable, "-B", RUN_JSON]]
    if case == "minimum":
        for host in both:  # only the first one has a clock for a test
            usual, small = (re.sub(rb'"elapsed_seconds":[^,}]*', b"", text) for text in (
                report(host + request, SMALLEST), too_small(host + request, BELOW)))
            assert small == usual, (host, small[:2000])
    elif case == "usage":
        for text in ("64M", "-1", str(1 << 64), "+437888", " 437888", ""):
            refused(both, request, 2, USAGE, text)
            refused(both, request + [f"{FLAG}={text}"], 2, USAGE)
        refused(both, request + [FLAG], 2, USAGE)
    elif case == "flag":
        unlimited = report([runner, *request])
        # The variable is not read beside the flag, usable or not.
        for limit in ("64M", BELOW):
            assert report([runner, *request, FLAG, str(SMALLEST)], limit) == unlimited
        refused(both, request + [FLAG, "64M"], 2, USAGE, SMALLEST)
        assert too_small([runner, *request, FLAG, str(BELOW)], SMALLEST) == unlimited
    elif case == "report":
        unlimited = report([runner, *request])
        document = json.loads(unlimited)
        assert document["trades"] and len(document["equity_curve"]) > bars // 2, (
            f"NOT COMPARED: {len(document['trades'])} trades, "
            f"{len(document['equity_curve'])} equity points")
        for limit in (SMALLEST, 67_108_864):
            assert report([runner, *request], limit) == unlimited, limit
            assert report([runner, *request, FLAG, str(limit)]) == unlimited, limit
    elif case == "paths":
        # Some need more than this test gives them. No clock is fixed, because each reads its own in
        # another order: a run with a window asks for it before it has a strategy.
        for extra in run_paths(module, work, spill):
            too_small([runner, *base, *extra], BELOW, None, ())
    elif case == "missing":
        refused(both, without_setter, 1,
                ("strategy_library_incompatible", {"reason": "setter_missing"}), SMALLEST)
    elif case == "unset":
        # This module has no setter, so asking for one would refuse the run.
        assert json.loads(report([runner, *without_setter]))["engine"] == "pineforge"
    elif case == "entrypoint":
        entrypoint(through_entrypoint(runner, module, chart, aux, work))
    elif case in COUNTS:
        count(case, both, request, through_entrypoint(runner, module, chart, aux, work))
    elif case in ("array_elements", "matrix_elements", "map_pairs"):
        lists(case, both, request, without_setter, through_entrypoint(runner, module, chart, aux, work))
    elif case in ("magnifier_not_set", "magnifier_false"):
        magnifier(["false"] if case == "magnifier_false" else [None, ""], both, request,
                  through_entrypoint(runner, module, chart, aux, work))
    else:
        raise ValueError(case)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
