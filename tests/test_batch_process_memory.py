# SPDX-License-Identifier: Apache-2.0
"""One memory limit for the whole batch process: counted before the run, kept during it."""
import json
from pathlib import Path
import sys
import tempfile
import time

from kept_pages import compares_memory
from test_batch_aux_security import FEED, FRAME, HEADER, MINUTE, START, bar
from test_batch_memory_limit import FIXED_CLOCK, USAGE, launch

PLAN = "--memory-plan"
LIMIT = "--process-memory-limit"
VARIABLE = "PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES"
INDEX = "--symbol-feeds"
MIB = 1 << 20
GIB = 1 << 30
BAR = 48  # pf_bar_t
CLOSE = 8  # the close time that every feed of an index has
PARTS = ("program", "bars", "reading", "engine", "outputs", "report", "spare")
# The peak of a child begins with the size of the process that starts it, so a
# small one starts the run. Its own limit protects the machine from a run that
# keeps no limit.
STARTER = """
import os, resource, sys
resource.setrlimit(resource.RLIMIT_DATA, (4 << 30, 4 << 30))
child = os.posix_spawn(sys.argv[2], sys.argv[2:], os.environ)
_, status, usage = os.wait4(child, 0)
with open(sys.argv[1], "w") as end:
    code = os.WEXITSTATUS(status) if os.WIFEXITED(status) else -os.WTERMSIG(status)
    end.write(f"{code} {usage.ru_maxrss * 1024}")
"""


def bars(path, count, minutes, price=100):
    path.write_text(HEADER + "".join(bar(START + i * minutes * MINUTE, price + i % 50)
                                     for i in range(count)), encoding="utf-8")
    return path


def feeds(work, table):
    index = work / "index.json"
    index.write_text(json.dumps(table), encoding="utf-8")
    return [INDEX, index]


def binary(runner, source, symbol):
    target = source.with_suffix(".bin")
    launch([runner, "csv2bin", "--feed", "--symbol", symbol, "--tf", "1", source, target], 0)
    return target


def plan(command, settings=()):
    lines = launch([*command, PLAN], 0, extra=settings).splitlines()
    assert len(lines) == 1, lines
    return json.loads(lines[0])


def failure(command, status, settings=()):
    document = json.loads(launch(command, status, extra=settings))
    return (document["code"], document["args"]), document["error"]


def measured(command, work, settings=()):
    """The output and exit code of a run, and the most memory the system saw it use."""
    end = work / "end"
    output = launch([sys.executable, "-I", "-S", "-c", STARTER, end, *command], 0,
                    extra={**FIXED_CLOCK, **dict(settings)})
    code, peak = map(int, end.read_text(encoding="utf-8").split())
    return output, code, peak


def counted_bars(runner, command, work):
    """Every file counts, also a feed that the script never asks for."""
    alone = plan(command)
    assert alone["bars"] == 6 * BAR, alone
    aux = plan([*command, FEED, bars(work / "aux.csv", 30, 1), FRAME, "1"])
    assert aux["bars"] - alone["bars"] == 30 * 2 * BAR, aux

    text = bars(work / "text.csv", 40, 1)
    # Other line ends, and empty lines, which hold no bar.
    text.write_bytes(text.read_bytes().replace(b"\n", b"\r\n") + b"\r\n\r\n")
    fast = binary(runner, bars(work / "fast.csv", 25, 1), "TEST:B")
    indexed = plan([*command, *feeds(work, {
        "symbols": {"TEST:A": {"feeds": {"1": text.name}}, "TEST:B": {"feeds": {"1": fast.name}}},
        "own_feeds": {"60": bars(work / "own.csv", 12, 60).name},
    })])
    assert indexed["bars"] - alone["bars"] == \
        (40 + 25) * (BAR + CLOSE) + 12 * (2 * BAR + CLOSE), indexed


def nothing_runs(command, work):
    sink = work / "report.sink"
    document = plan([*command, "--report-sink", sink])
    assert not sink.exists() and "trades" not in document, document


def limit_parts(command):
    # The variable is not read beside the flag.
    document = plan([*command, LIMIT, str(GIB)], {VARIABLE: "64M"})
    assert document["limit_bytes"] == document["total_bytes"] == GIB, document
    assert plan(command, {VARIABLE: str(GIB)}) == document
    # Beside a limit for the stores the smaller number counts.
    left = document["stores"]
    for given, used in ((1_000_000, 1_000_000), (left + 1, left)):
        both = plan([*command, LIMIT, str(GIB), "--memory-limit", str(given)])
        assert both["stores"] == used, both


def below_minimum(command, chart, work):
    smallest = plan(command)["minimum_bytes"]
    assert measured([*command, LIMIT, str(smallest)], work)[1] == 0
    # With a word in place of a price the bars can no longer be read.
    chart.write_bytes(chart.read_bytes().replace(b",100,", b",ten,", 1))
    assert failure([*command, LIMIT, str(smallest)], 1)[0][0] == "chart_bars_unreadable"
    answer, text = failure([*command, LIMIT, str(smallest - 1)], 1)
    assert answer == ("setting_rejected", {
        "input": "process_memory_limit", "reason": "value_below_minimum",
        "minimum_bytes": str(smallest)}), (answer, text)
    assert all(part in text for part in PARTS), text


def refused_at_once(command, work):
    """Bars that cannot fit are counted, not loaded."""
    name = bars(work / "minutes.csv", 200_000, 1).name
    command = [*command, *feeds(work, {"symbols": {
        f"TEST:S{i}": {"feeds": {"1": name}} for i in range(10)}})]
    document = plan(command)
    limit = document["program"] + document["bars"] - 1
    start = time.monotonic()
    answer, text = failure([*command, LIMIT, str(limit)], 1)
    seconds = time.monotonic() - start
    print(f"refused in {seconds:.3f} s", flush=True)
    assert answer[0] == "setting_rejected" and seconds < 1, (seconds, text)


def enough(command, work, settings, name):
    """The smallest limit is enough, and no accepted limit changes the report."""
    unlimited, code, _ = measured(command, work, settings)
    document = json.loads(unlimited)
    assert code == 0 and (document.get("outputs") or document["trades"]), \
        f"NOT COMPARED: {unlimited[:2000]!r}"
    smallest = plan(command, settings)["minimum_bytes"]
    wrong = []
    for more in (0, 16, 64):
        limit = smallest + more * MIB
        output, code, peak = measured([*command, LIMIT, str(limit)], work, settings)
        same = output == unlimited
        print(f"{name}: limit {limit} peak {peak} distance {limit - peak} exit {code} "
              f"{'same report' if same else output[:500]}", flush=True)
        above = compares_memory(f"highest use {peak} bytes, limit {limit} bytes") and peak > limit
        if code or not same or above:
            wrong.append(limit)
    assert not wrong, f"{name}: {wrong}"


def other_symbols(runner, module, work, count, rows):
    chart = bars(work / "hours.csv", rows // 60, 60)
    files = [bars(work / f"s{i}.csv", rows, 1, 10 * (i + 1)) for i in range(count)]
    for kind in ("CSV", "binary"):
        if kind == "binary":
            files = [binary(runner, file, f"TEST:S{i}") for i, file in enumerate(files)]
        index = feeds(work, {"symbols": {
            f"TEST:S{i}": {"feeds": {"1": file.name}} for i, file in enumerate(files)}})
        enough([runner, "--so", module, "--ohlcv", chart, "--input-tf", "60", "--script-tf", "60",
                "--spill-dir", work, *index], work, {"TEST_OTHER_SYMBOLS": str(count)},
               f"{count} symbols with {rows} bars, {kind}")


def any_trades(command, chart, work):
    """Three trades and 25,000 have the same smallest limit, and both stay under it."""
    bars(chart, 100_000, 5)
    smallest = set()
    for step in (40_000, 400, 4):
        settings = {"TEST_TRADE_STEP": str(step)}
        enough(command, work, settings, f"a trade every {step} bars")
        smallest.add(plan(command, settings)["minimum_bytes"])
    assert len(smallest) == 1, smallest


def memory_used_up(command, work, how):
    limit = plan(command)["minimum_bytes"] + 16 * MIB
    output, code, peak = measured([*command, LIMIT, str(limit)], work, {"TEST_FILL_MEMORY": how})
    print(f"{how}: limit {limit} peak {peak} distance {limit - peak} exit {code}", flush=True)
    document = json.loads(output)
    assert (code, document["code"], document["args"]) == (1, "out_of_memory", {}), document
    assert all(part in document["error"] for part in (str(limit), *PARTS)), document
    if compares_memory(f"highest use {peak} bytes, limit {limit} bytes"):
        assert peak <= limit, document


def run(case, runner, module, missing, work):
    chart = bars(work / "chart.csv", 6, 5)
    frames = ["--ohlcv", chart, "--input-tf", "5", "--script-tf", "5"]
    spill = ["--spill-dir", work]
    unspilled = [runner, "--so", module, *frames]
    command = [*unspilled, *spill]
    if case == "plan_bars":
        counted_bars(runner, command, work)
    elif case == "plan_only":
        nothing_runs(command, work)
    elif case == "plan_unknown":
        document = plan([runner, "--so", missing, *frames, *spill])
        assert document["program"] and document["engine"] is None, document
        assert document["stores"] is None and document["minimum_bytes"] is None, document
    elif case == "plan_sums":
        document = plan(command)
        assert document["engine"] is not None, "NOT COMPARED: the engine counted nothing"
        assert document["minimum_bytes"] == sum(document[part] for part in PARTS) \
            + document["engine_parts"]["smallest_stores"], document
        # A list of 100,000 numbers with twice the room, and its old block while it grows.
        lists = plan(command, {"TEST_LISTS": "1"})
        assert lists["engine_parts"]["lists"] == 3 * 800_000, lists
        assert lists["engine"] - document["engine"] == 3 * 800_000, lists
    elif case == "plan_refused":
        for extra in (["--profile", "jailed"], ["--bench"], ["--report-replay"], ["--metrics-only=auto"],
                      ["--capabilities-json"], ["--validate-window-only"]):
            assert failure([*unspilled, PLAN, *extra], 2)[0] == USAGE, extra
    elif case == "limit_refused":
        for extra in (["--profile", "jailed"], ["--bench"], ["--report-replay"], ["--metrics-only=auto"]):
            assert failure([*unspilled, LIMIT, str(GIB), *extra], 2)[0] == USAGE, extra
        # This starts no run, so there is nothing to limit.
        launch([runner, "--so", module, "--capabilities-json"], 0, extra={VARIABLE: "1"})
    elif case == "limit_usage":
        for text in ("64M", "-1", str(1 << 64), "+1", " 1", ""):
            assert failure([*command, f"{LIMIT}={text}"], 2)[0] == USAGE, text
            assert failure(command, 2, {VARIABLE: text})[0] == USAGE, text
        assert failure([*command, LIMIT], 2)[0] == USAGE
    elif case == "limit_missing":
        assert failure([runner, "--so", missing, *frames, *spill, LIMIT, str(GIB)], 1)[0] == \
            ("strategy_library_incompatible", {"reason": "setter_missing"})
    elif case == "limit_parts":
        limit_parts(command)
    elif case == "limit_minimum":
        below_minimum(command, chart, work)
    elif case == "limit_at_once":
        refused_at_once(command, work)
    elif case in ("limit_throws", "limit_noexcept"):
        memory_used_up(command, work, case[len("limit_"):])
    elif case == "limit_outputs":
        bars(chart, 20_000, 5)
        enough([*command, "--outputs"], work, {"PINEFORGE_TEST_DECLARED_SERIES": "8"},
               "20000 bars with 8 recorded series")
    elif case == "trades":
        any_trades(command, chart, work)
    elif case.startswith("symbols_"):
        other_symbols(runner, module, work, *map(int, case.split("_")[1:]))
    else:
        raise ValueError(case)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
