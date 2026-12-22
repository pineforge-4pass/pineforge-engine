# SPDX-License-Identifier: Apache-2.0
"""One memory limit for the whole batch process: counted before the run, kept during it."""
import json
import os
from pathlib import Path
import re
import stat
import statistics
import subprocess
import sys
import tempfile
import time

from kept_pages import compares_memory
from test_batch_aux_security import FEED, FRAME, HEADER, MINUTE, START, bar
from test_batch_memory_limit import FIXED_CLOCK, USAGE, launch, through_entrypoint

PLAN = "--memory-plan"
LIMIT = "--process-memory-limit"
VARIABLE = "PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES"
WORK_LIMIT = "--work-file-limit"
WORK_VARIABLE = "PINEFORGE_WORK_FILE_LIMIT_BYTES"
RECORD = "--memory-record"
RECORD_VARIABLE = "PINEFORGE_MEMORY_RECORD"
INDEX = "--symbol-feeds"
MIB = 1 << 20
GIB = 1 << 30
BAR = 48  # pf_bar_t
CLOSE = 8  # the close time that every feed of an index has
PARTS = ("program", "bars", "reading", "engine", "arena", "outputs", "report", "spare")
FILES = ("work files of the engine", "all files at one moment", "report")
# A jailed run writes no file: its work files lie in an area that its caller makes.
JAILED = ["--profile", "jailed"]
HIGH_WATER = "scratch_arena_high_water_bytes"
MODE = ("run_profile", "scratch_arena_jailed", "scratch_arena_bytes", HIGH_WATER)
# No file may grow under this start.
NO_FILES = ["/bin/sh", "-c", 'ulimit -f 0 && exec "$0" "$@"']
# The peak of a child begins with the size of the process that starts it, so a
# small one starts the run. Its own limit protects the machine from a run that
# keeps no limit. It makes the area of a jailed run and passes it on.
STARTER = """
import os, resource, sys, time
resource.setrlimit(resource.RLIMIT_DATA, (4 << 30, 4 << 30))
size = int(os.environ.get("PF_SCRATCH_ARENA_BYTES", "0"))
if size:
    import fcntl
    area = os.memfd_create("scratch-area", os.MFD_ALLOW_SEALING)
    os.ftruncate(area, size)
    fcntl.fcntl(area, 1033, 7)  # F_ADD_SEALS: its size stays as it is
    os.dup2(area, 5)
start = time.monotonic()
child = os.posix_spawn(sys.argv[2], sys.argv[2:], os.environ)
_, status, usage = os.wait4(child, 0)
seconds = time.monotonic() - start
with open(sys.argv[1], "w") as end:
    code = os.WEXITSTATUS(status) if os.WIFEXITED(status) else -os.WTERMSIG(status)
    end.write(f"{code} {usage.ru_maxrss * 1024} {seconds}")
"""


def bars(path, count, minutes, price=100):
    path.write_text(HEADER + "".join(bar(START + i * minutes * MINUTE, price + i % 50)
                                     for i in range(count)), encoding="utf-8")
    return path


def feeds(work, table):
    index = work / "index.json"
    index.write_text(json.dumps(table), encoding="utf-8")
    return [INDEX, index]


def others(one_minute):
    """An index with one file, or one number of bars, for each other symbol."""
    return {"symbols": {f"TEST:S{i}": {"feeds": {"1": one}} for i, one in enumerate(one_minute)}}


def binary(runner, source, symbol, kind="--feed"):
    target = source.with_suffix(".bin")
    launch([runner, "csv2bin", kind, "--symbol", symbol, "--tf", "1", source, target], 0)
    return target


def plan(command, settings=()):
    lines = launch([*command, PLAN], 0, extra=settings).splitlines()
    assert len(lines) == 1, lines
    return json.loads(lines[0])


def failure(command, status, settings=()):
    document = json.loads(launch(command, status, extra=settings))
    return (document["code"], document["args"]), document["error"]


def timed(command, work, settings=()):
    """The output and exit code of a run, the most memory the system saw it use, and its time."""
    end = work / "end"
    output = launch([sys.executable, "-I", "-S", "-c", STARTER, end, *command], 0,
                    extra={**FIXED_CLOCK, **dict(settings)})
    code, peak, seconds = end.read_text(encoding="utf-8").split()
    return output, int(code), int(peak), float(seconds)


def measured(command, work, settings=()):
    return timed(command, work, settings)[:3]


def recorded(path):
    lines = path.read_text(encoding="utf-8").splitlines()
    assert len(lines) == 1, lines
    return json.loads(lines[0])


def closed_trades(report):
    return int(re.search(rb'"total_trades":(\d+)', report)[1])


def area(size):
    """The settings of a run whose caller has made an area of this size."""
    return {"PF_SCRATCH_ARENA_FD": "5", "PF_SCRATCH_ARENA_BYTES": str(size)}


def without(report, *fields):
    """The bytes of a report without these fields."""
    for field in fields:
        report, found = re.subn(rb'"%b":("[^"]*"|[^,}]*)' % field.encode(), b"", report)
        assert found, (field, report[:2000])
    return report


def whole_mib(number):
    return -(-number // MIB) * MIB


def by_sum(formula, chart, symbols=(), own=(), aux=0, size=None):
    """The number of a run, its files, both numbers of its container and the area of a
    jailed run, worked out by hand from the small file. `size`: that of the bar files,
    when they are not binary."""
    # An auxiliary feed counts at least as many bars as the chart has.
    aux = max(aux, chart) if aux else 0
    feed = sum(symbols) + sum(own)
    n = formula["chart_bar_bytes"] * chart
    n += formula["feed_bar_bytes"] * sum(symbols)
    n += formula["own_feed_bar_bytes"] * sum(own)
    n += formula["aux_bar_bytes"] * aux
    n += formula["symbol_bytes"] * len(symbols)
    n += formula["feed_bytes"] * (len(symbols) + len(own))
    files = formula["bar_file_bytes"] * (chart + feed + aux) if size is None else size
    work = formula["chart_bar_work_bytes"] * chart
    work += formula["feed_bar_room_bytes"] * feed + formula["aux_bar_room_bytes"] * aux
    room = None
    if "scratch_area_least_bytes" in formula:
        room = max(formula["scratch_area_least_bytes"], whole_mib(formula["work_file_fixed_bytes"] + work))
        n += room
    else:
        files += work + formula["chart_bar_report_bytes"] * chart
    n += n // formula["spare_divisor"]
    container = formula["container_fixed_bytes"] + n
    return (formula["fixed_bytes"] + n, files, whole_mib(container + files),
            whole_mib(container + (files if room else 0)), room)


def totals(document):
    return (*(document[key] for key in
              ("total_bytes", "files_bytes", "container_bytes", "container_disk_bytes")),
            document.get("scratch_area_bytes"))


def ending(document):
    """How both sentences about a limit end: the option to raise, and what was not counted in full."""
    places = "".join(f"; not counted in full: {names}" for names in document["open"].values())
    return f"; raise {LIMIT}{places}"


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
    # A report channel is counted for the container, and it is not opened.
    document["container_bytes"] += 32 * MIB
    document["container_disk_bytes"] += 32 * MIB
    document["formula"]["container_fixed_bytes"] += 32 * MIB
    for channel, settings in ((["--report-channel", "supervised/v1", "--terminal-status-fd=98",
                                "--report-sink-fd", "99"], {}),
                              ([], {"PINEFORGE_REPORT_CHANNEL": "supervised/v1"})):
        assert plan([*command, *channel], settings) == document, channel


def every_count(script, work):
    """From no bar up: the same numbers by the sum, from counts alone and from both kinds of files."""
    document = plan(script)
    keys, small = list(document), document["formula"]
    # Two keys belong to the area of a jailed run.
    size, least = (["scratch_area_bytes"], ["scratch_area_least_bytes"]) if "jailed" in script else ([], [])
    assert keys[keys.index("total_bytes"):keys.index("open")] == [
        "total_bytes", "files_bytes", "container_bytes", "container_disk_bytes", *size], keys
    first = ["version", "fixed_bytes", "container_fixed_bytes", "bar_file_bytes", "work_file_fixed_bytes",
             *least, "chart_bar_work_bytes", "chart_bar_report_bytes", "feed_bar_room_bytes",
             "aux_bar_room_bytes"]
    assert list(small)[:len(first)] == first, small
    assert small["fixed_bytes"] % MIB == 0, small
    assert small["work_file_fixed_bytes"] == 4 * MIB, small
    # The shell and the system's pages, and the small files.
    assert small["container_fixed_bytes"] - small["fixed_bytes"] == (8 + 4) * MIB, small
    # Beside an auxiliary feed two numbers for each chart bar lie in files, and no row.
    assert (small["bar_file_bytes"], small["feed_bar_room_bytes"], small["aux_bar_room_bytes"]) == \
        (BAR, CLOSE, 2 * CLOSE), small
    text, fast = work / "rows.csv", work / "rows.bin"
    for rows in (0, 1, 999, 1_000, 1_000_000):
        # A plan reads the lines of a text file and the size of a binary one.
        text.write_text(HEADER + "0\n" * rows, encoding="utf-8")
        with fast.open("wb") as file:
            file.truncate(rows * BAR)
        for count in (0, 1, 5, 10):
            # A text file counts with its own size.
            sizes = {text.name: text.stat().st_size * (1 + count)}
            for chart, feed in ((["--chart-bars", str(rows)], rows), (["--ohlcv", text], text.name),
                                (["--ohlcv-bin", fast], fast.name)):
                wanted = by_sum(small, rows, [rows] * count, size=sizes.get(feed))
                document = plan([*script, *chart, *feeds(work, others([feed] * count))])
                assert totals(document) == wanted, (rows, count, feed, wanted, document)

    own = {"symbols": {}, "own_feeds": {"60": 12}}
    for chart_rows, aux_rows in ((30, 90), (90, 30)):
        counts = plan([*script, "--chart-bars", str(chart_rows), "--aux-bars", str(aux_rows), *feeds(work, own)])
        wanted = by_sum(small, chart_rows, own=[12], aux=aux_rows)
        assert totals(counts) == wanted, (wanted, counts)
    texts = [bars(work / "chart.csv", 30, 5), bars(work / "aux.csv", 90, 1), bars(work / "own.csv", 12, 60)]
    own["own_feeds"]["60"] = texts[2].name
    files = plan([*script, "--ohlcv", texts[0], FEED, texts[1], FRAME, "1", *feeds(work, own)])
    wanted = by_sum(small, 30, own=[12], aux=90, size=sum(file.stat().st_size for file in texts))
    assert totals(files) == wanted, (wanted, files)


def area_of_a_plan(script, work):
    """A plan names the area before there is one. One of that size changes nothing."""
    chart = bars(work / "minutes.csv", 1_000, 1)
    for rows in (["--chart-bars", "200000"], ["--ohlcv", chart]):
        document = plan([*script, *rows])
        assert plan([*script, *rows], area(document["scratch_area_bytes"])) == document, rows
    # 4 MiB and 896 bytes for each bar, raised to whole MiB, and never under 128 MiB.
    for rows, size in ((1_000, 128), (100_000, 128), (200_000, 175)):
        document = plan([*script, "--chart-bars", str(rows)])
        assert document["arena"] == document["scratch_area_bytes"] == size * MIB, (rows, document)
    # An area of another size counts as it is, and the plan still names what the run needs.
    made = plan([*script, "--chart-bars", "1000"], area(GIB))
    assert (made["arena"], made["scratch_area_bytes"]) == (GIB, 128 * MIB), made


def three_symbols(script, work):
    """One number by the sum, from counts and from files, and a run that takes it stays under it."""
    settings = {"TEST_OTHER_SYMBOLS": "2", "TEST_DAILY_REQUEST": "1"}
    ranges = [100_000, 40_000, 7_000]
    wanted = by_sum(plan(script, settings)["formula"], ranges[0], ranges[1:])
    frames = ["--input-tf", "1", "--script-tf", "1"]
    counts = plan([*script, *frames, "--chart-bars", str(ranges[0]),
                   *feeds(work, others(ranges[1:]))], settings)
    assert totals(counts) == wanted, (wanted, counts)

    chart, *files = [bars(work / f"range{rows}.csv", rows, 1) for rows in ranges]
    command = [*script, *frames, "--ohlcv", chart, "--spill-dir", work,
               *feeds(work, others(file.name for file in files))]
    assert enough(command, work, settings, "three symbols with their own ranges") == wanted[0]
    line = recorded(work / "run.memory")
    assert [line["chart_bars"], *line["feed_bars"]] == ranges, line


def counts_refused(script, chart, work):
    """A number of bars belongs to a plan, and never stands beside the file."""
    run = [*script, "--input-tf", "5", "--script-tf", "5", "--spill-dir", work]
    for extra in (["--chart-bars", "6"], ["--ohlcv", chart, "--aux-bars", "6"],
                  [PLAN, "--ohlcv", chart, "--chart-bars", "6"], [PLAN, "--chart-bars", "6x"],
                  [PLAN, "--chart-bars", "-1"], [PLAN, "--chart-bars", str(1 << 31)],
                  [PLAN, "--chart-bars"]):
        assert failure([*run, *extra], 2)[0] == USAGE, extra
    refusal = ("symbol_feeds_refused", {"reason": "feed_path_invalid"})
    for feed, extra in ((6, []), (6, [LIMIT, "auto"]), (-1, [PLAN]), (1.5, [PLAN])):
        request = [*run, "--ohlcv", chart, *feeds(work, others([feed])), *extra]
        assert failure(request, 1)[0] == refusal, (feed, extra)


def every_start(runner, module, chart, work):
    """20 starts, with short and long paths and environments, name one number."""
    numbers, starts = set(), []
    for i in range(20):
        place = work / ("p" * (12 * i + 1))
        place.mkdir()
        library, rows = place / module.name, place / chart.name
        library.symlink_to(module.resolve())
        rows.symlink_to(chart.resolve())
        result = subprocess.run(
            [runner, "--so", library, "--ohlcv", rows, PLAN], capture_output=True, check=True,
            env={**os.environ, "TEST_LONG": "x" * 5_000 * i, "PF_BATCH_DIAGNOSTIC_FD": "2"})
        numbers.add(json.loads(result.stdout)["total_bytes"])
        starts.append(int(re.search(rb"start bytes (\d+)", result.stderr)[1]))
    print(f"the program holds {min(starts)} to {max(starts)} bytes when it starts", flush=True)
    assert len(numbers) == 1, numbers


def changed_settings(script):
    """The small file of a strategy holds until one of these two changes, not for the others."""
    old = plan(script)["formula"]
    for extra in (["--overrides", '{"pyramiding":"10000"}'], ["--memory-limit", str(64 * MIB)]):
        assert plan([*script, *extra])["formula"]["fixed_bytes"] > old["fixed_bytes"], extra
    for extra in (["--input-tf", "1", "--script-tf", "D"], ["--chart-tz", "America/New_York"],
                  ["--bar-magnifier", "true", "--magnifier-samples", "50"]):
        assert plan([*script, *extra])["formula"] == old, extra


def every_target(script, work):
    """The same one-minute bars take no more memory for a larger target timeframe."""
    chart = bars(work / "minutes.csv", 100_000, 1)
    index = feeds(work, others(bars(work / f"s{i}.csv", 100_000, 1).name for i in range(2)))
    numbers = []
    for target in ("1", "5", "60", "D"):
        command = [*script, "--ohlcv", chart, "--input-tf", "1", "--script-tf", target,
                   "--spill-dir", work, *index]
        numbers.append(enough(command, work, {}, f"target timeframe {target}"))
    assert set(numbers) == {numbers[0]}, numbers


def limit_parts(command):
    usual = plan(command)
    smallest = usual["minimum_bytes"]
    # 48 MiB more for the stores and 16 that stay free for the script.
    assert usual["total_bytes"] == smallest + 64 * MIB, usual
    assert "process_memory_limit" not in usual, usual
    # Half of what lies above the minimum goes to the engine's stores. The
    # variable is not read beside the flag.
    limit = smallest + 10_000_000
    document = plan([*command, LIMIT, str(limit)], {VARIABLE: "64M"})
    least = document["engine_parts"]["smallest_stores"]
    assert document["process_memory_limit"] == limit, document
    assert document["stores"] == least + 5_000_000, document
    assert document["total_bytes"] == usual["total_bytes"], document
    assert plan(command, {VARIABLE: str(limit)}) == document
    # The word stands for the number itself.
    automatic = plan([*command, LIMIT, "auto"], {VARIABLE: "64M"})
    assert automatic["process_memory_limit"] == usual["total_bytes"], automatic
    assert plan(command, {VARIABLE: "auto"}) == automatic
    # No more than 16 MiB stay free, and the stores never pass their usual sizes.
    wide = plan([*command, LIMIT, str(smallest + 100 * MIB)])
    assert wide["stores"] == least + 84 * MIB, wide
    most = [plan([*command, LIMIT, str(limit)])["stores"] for limit in (8 * GIB, 16 * GIB)]
    assert most[0] == most[1] < GIB, most
    # Beside a limit for the stores the smaller number counts.
    for given, used in ((1_000_000, 1_000_000), (least + 5_000_001, least + 5_000_000)):
        capped = [*command, "--memory-limit", str(given)]
        smallest = plan(capped)["minimum_bytes"]
        both = plan([*capped, LIMIT, str(smallest + 10_000_000)])
        assert both["stores"] == used, both
        assert both["total_bytes"] == smallest - least + given + 16 * MIB, both
    # The number of the run has room for all of it.
    for size in (8, 16, 32, 64):
        both = plan([*command, LIMIT, "auto", "--memory-limit", str(size * MIB)])
        assert both["stores"] == size * MIB, both


def below_minimum(command, chart, work):
    document = plan(command)
    smallest = document["minimum_bytes"]
    assert measured([*command, LIMIT, str(smallest)], work)[1] == 0
    # With a word in place of a price the bars can no longer be read.
    chart.write_bytes(chart.read_bytes().replace(b",100,", b",ten,", 1))
    assert failure([*command, LIMIT, str(smallest)], 1)[0][0] == "chart_bars_unreadable"
    answer, text = failure([*command, LIMIT, str(smallest - 1)], 1)
    assert answer == ("setting_rejected", {
        "input": "process_memory_limit", "reason": "value_below_minimum",
        "minimum_bytes": str(smallest)}), (answer, text)
    assert all(part in text for part in PARTS) and text.endswith(ending(document)), (text, document)


def refused_at_once(command, work):
    """Bars that cannot fit are counted, not loaded."""
    name = bars(work / "minutes.csv", 200_000, 1).name
    command = [*command, *feeds(work, others([name] * 10))]
    document = plan(command)
    limit = document["program"] + document["bars"] - 1
    start = time.monotonic()
    answer, text = failure([*command, LIMIT, str(limit)], 1)
    seconds = time.monotonic() - start
    print(f"refused in {seconds:.3f} s", flush=True)
    assert answer[0] == "setting_rejected" and seconds < 1, (seconds, text)


def enough(command, work, settings, name):
    """The smallest limit is enough, so is the program's own number, and no accepted
    limit changes the report. The record says the same as the plan. Returns the number."""
    unlimited, code, _, usual = timed(command, work, settings)
    assert code == 0 and (b'"outputs":{' in unlimited or closed_trades(unlimited)), \
        f"NOT COMPARED: {unlimited[:2000]!r}"
    document = plan(command, settings)
    smallest, number = document["minimum_bytes"], document["total_bytes"]
    record = work / "run.memory"
    wrong = []
    for given in (smallest, smallest + 16 * MIB, smallest + 64 * MIB, "auto"):
        limit = number if given == "auto" else given
        output, code, peak, seconds = timed([*command, LIMIT, str(given), RECORD, record],
                                            work, settings)
        line = recorded(record)
        same = output == unlimited
        print(f"{name}: number {number} limit {limit}{' (auto)' if given == 'auto' else ''} "
              f"peak {peak} = {peak / number:.3f} of the number, distance {limit - peak}, "
              f"{seconds:.3f} s, {usual:.3f} s without a limit, exit {code} "
              f"{'same report' if same else output[:500]}", flush=True)
        above = compares_memory(f"highest use {peak} bytes, limit {limit} bytes") \
            and max(peak, line["peak_bytes"]) > limit
        if (code or not same or above
                or (line["number_bytes"], line["limit_bytes"]) != (number, limit)
                or (line["trades"], line["code"]) != (closed_trades(output), None)):
            wrong.append((given, line))
    assert not wrong, f"{name}: {wrong}"
    return number


def enough_with_area(command, work, settings, name):
    """The same for a jailed run with an area of the size that its plan names. What the area
    held counts on top of the program's own memory. Returns the most that it held."""
    command = [*command, *JAILED]
    document = plan(command, settings)
    smallest, number, size = (document[key] for key in ("minimum_bytes", "total_bytes", "scratch_area_bytes"))
    settings = {**settings, **area(size)}
    unlimited, code, _ = measured(command, work, settings)
    assert code == 0 and (b'"outputs":{' in unlimited or closed_trades(unlimited)), \
        f"NOT COMPARED: {unlimited[:2000]!r}"
    record = work / "run.memory"
    wrong, most = [], 0
    for given, limit in ((smallest, smallest), ("auto", number)):
        output, code, peak = measured([*command, LIMIT, str(given), RECORD, record], work, settings)
        assert code == 0, (name, given, output[:2000])
        line, held = recorded(record), json.loads(output)["diagnostics"][HIGH_WATER]
        most = max(most, held)
        same = without(output, HIGH_WATER) == without(unlimited, HIGH_WATER)
        figures = (f"{name}: limit {limit}, highest use {peak} and {held} of the area of {size}, "
                   f"{(peak + held) / limit:.3f} of the limit")
        print(f"{figures}, {'same' if same else 'another'} report", flush=True)
        above = compares_memory(figures) and max(peak, line["peak_bytes"]) + held > limit
        if (not same or above or (line["number_bytes"], line["limit_bytes"]) != (number, limit)
                or (line["trades"], line["code"]) != (closed_trades(output), None)):
            wrong.append((given, line))
    assert not wrong, f"{name}: {wrong}"
    return most


def area_for_trades(script, work, rows):
    """A closed trade on every bar fits into the area, and into the number."""
    chart = long_prices(work / "minutes.csv", rows, 1)
    command = [*script, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1",
               "--overrides", '{"commission_value":"0.03"}']
    few, every = (enough_with_area(command, work, {"TEST_TRADE_STEP": str(step)},
                                   f"{rows} bars, {step} for each trade") for step in (rows // 2, 1))
    print(f"area: {few / rows:.1f} bytes for each bar, {(every - few) / (rows - 4):.1f} for each closed trade",
          flush=True)


def area_too_small(command, chart, work):
    """The sentence for a full area names the size that the run needs."""
    bars(chart, 20_000, 5)
    command, record = [*command, *JAILED], work / "run.memory"
    needed = plan(command)["scratch_area_bytes"]
    output, code, _ = measured([*command, LIMIT, "auto", RECORD, record], work,
                               {"TEST_TRADE_STEP": "1", **area(MIB)})
    told = json.loads(output)
    assert (code, told["code"], told["reason"]) == (1, "report_sink_failed", "arena_exhausted"), told
    assert told["error"].endswith(f"scratch_area_bytes: {needed}"), (needed, told)
    assert recorded(record)["code"] == told["code"], told


def same_report_without_files(command, work):
    """A jailed run tells the same as an ordinary one, also where no file may grow and the
    report goes into a pipe."""
    usual = without(launch([*command, "--spill-dir", work], 0, extra=FIXED_CLOCK), *MODE)
    command = [*command, *JAILED]
    document = plan(command)
    assert json.loads(launch([*NO_FILES, *command, PLAN], 0)) == document
    for start, options in (([], []), (NO_FILES, []), (NO_FILES, [LIMIT, "auto"])):
        output, code, _ = measured([*start, *command, *options], work, area(document["scratch_area_bytes"]))
        assert code == 0 and without(output, *MODE) == usual, (start, options, output[:2000], usual[:2000])


def other_symbols(runner, module, work, count, rows, jailed=False):
    # Without another symbol the chart itself has the one-minute bars.
    minutes = 60 if count else 1
    chart = ["--ohlcv", bars(work / "chart.csv", rows // minutes, minutes)]
    files = [bars(work / f"s{i}.csv", rows, 1, 10 * (i + 1)) for i in range(count)]
    for kind in ("CSV", "binary"):
        if kind == "binary":
            files = [binary(runner, file, f"TEST:S{i}") for i, file in enumerate(files)]
            if not count:
                chart = ["--ohlcv-bin", binary(runner, chart[1], "TEST:CHART", "--chart")]
        command = [runner, "--so", module, *chart, "--input-tf", str(minutes), "--script-tf", str(minutes),
                   *feeds(work, others(file.name for file in files))]
        settings = {"TEST_OTHER_SYMBOLS": str(count)}
        name = f"{count} symbols with {rows} bars, {kind}"
        if jailed:
            enough_with_area(command, work, settings, name)
        else:
            enough([*command, "--spill-dir", work], work, settings, name)


def any_trades(command, chart, work, most):
    """Two closed trades, 10,000 and the most that the same bars can hold: one number."""
    bars(chart, 4 * most + 1, 5)
    numbers = set()
    for closed in (2, 10_000, most):
        settings = {"TEST_TRADE_STEP": str(4 * most // closed)}
        numbers.add(enough(command, work, settings, f"{closed} closed trades"))
        assert recorded(work / "run.memory")["trades"] == closed
    assert len(numbers) == 1, numbers


def long_prices(path, count, minutes):
    """Bars whose prices have as many digits as a price can have, so that no row is longer."""
    path.write_text(HEADER + "".join(bar(START + i * minutes * MINUTE, 100 + i % 977 / 7)
                                     for i in range(count)), encoding="utf-8")
    return path


def on_disk(process, spill):
    """What the work files of a run take now: those that the engine writes, and the lists
    that the program makes for the report. Each file counts once, also without a name."""
    engine, lists = {}, {}
    for folder in (Path(f"/proc/{process}/fd"), spill):
        try:
            for entry in folder.iterdir():
                try:
                    name = os.readlink(entry) if entry.is_symlink() else ""
                    file = entry.stat()
                except FileNotFoundError:
                    continue  # closed or removed since
                if not stat.S_ISREG(file.st_mode) or name.startswith("/memfd:"):
                    continue  # the peak of the process counts what is no file
                if folder == spill or not file.st_nlink:
                    kind = lists if "/pineforge-batch-" in name and not file.st_nlink else engine
                    kind[file.st_dev, file.st_ino] = file.st_blocks * 512
        except (FileNotFoundError, PermissionError):
            pass  # the process has just ended
    return sum(engine.values()), sum(lists.values())


def left_in_files(command, work, rows, settings, symbols=0):
    """The most that these three take in one run, its closed trades, and whether all of it
    stays in the room that the plan has."""
    spill, report, errors = work / "spill", work / "report.json", work / "errors.txt"
    spill.mkdir(exist_ok=True)
    command = [*command, "--spill-dir", spill]
    document = plan(command, settings)
    env = {key: value for key, value in os.environ.items() if not key.startswith(("PINEFORGE_", "PF_"))}
    most = at_once = 0
    with report.open("wb") as output, errors.open("wb") as said:
        # With the smallest limit the engine keeps the least in memory.
        process = subprocess.Popen([*command, LIMIT, str(document["minimum_bytes"])],
                                   stdout=output, stderr=said, env={**env, **settings})
        while process.poll() is None:
            engine, lists = on_disk(process.pid, spill)
            most = max(most, engine)
            at_once = max(at_once, engine + lists + report.stat().st_blocks * 512)
            time.sleep(0.001)
    text = report.read_bytes()
    assert process.returncode == 0 and most, (most, text[:2000], errors.read_bytes()[-2000:])
    formula, closed = document["formula"], closed_trades(text)
    room = 4 * MIB + formula["chart_bar_work_bytes"] * rows + formula["feed_bar_room_bytes"] * rows * symbols
    report_room = formula["chart_bar_report_bytes"] * rows
    sizes, rooms = (most, at_once, len(text)), (room, room + report_room, report_room)
    print(f"{rows} bars, {closed} closed trades, {symbols} other symbols: " + "; ".join(
        f"{name} {size} of {its_room}, {size / rows:.1f} for each bar"
        for name, size, its_room in zip(FILES, sizes, rooms)), flush=True)
    return sizes, closed, all(size <= its_room for size, its_room in zip(sizes, rooms))


def every_file(script, work, rows, symbols):
    """What one bar, one closed trade and one bar of another symbol leave in files. This
    script does not say that it never reads its closed trades, so the engine keeps them all."""
    chart = long_prices(work / "minutes.csv", rows, 1)
    command = [*script, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1",
               "--overrides", '{"commission_value":"0.03"}']
    runs = [left_in_files(command, work, rows, {"TEST_TRADE_STEP": str(step)}) for step in (rows // 2, 10, 1)]
    runs.append(left_in_files([*command, *feeds(work, others([chart.name] * symbols))], work, rows,
                              {"TEST_TRADE_STEP": str(rows // 2), "TEST_OTHER_SYMBOLS": str(symbols)}, symbols))
    # The first order fills on the second bar, and the last trade is open at the end.
    assert [closed for _, closed, _ in runs] == [2, rows // 10, rows - 2, 2], runs
    few, _, every, more = [sizes for sizes, *_ in runs]
    for i, name in enumerate(FILES):
        print(f"{name}: {few[i] / rows:.1f} for each bar, {(every[i] - few[i]) / (rows - 4):.1f} for each "
              f"closed trade, {(more[i] - few[i]) / (symbols * rows):.1f} for each bar of another symbol", flush=True)
    assert all(fits for *_, fits in runs), "more in files than the plan has room for"


def every_series(command, chart, work, rows):
    """By hand: what one recorded value leaves in files."""
    long_prices(chart, rows, 5)
    runs = [left_in_files([*command, "--outputs"], work, rows, {"PINEFORGE_TEST_DECLARED_SERIES": str(count)})
            for count in (1, 9)]
    one, nine = [sizes for sizes, *_ in runs]
    for i, name in enumerate(FILES):
        print(f"{name}: {(nine[i] - one[i]) / (8 * rows):.1f} for each recorded value", flush=True)
    assert all(fits for *_, fits in runs), "more in files than the plan has room for"


def limit_for_files(command, work):
    """The strategy library finds a plain number in the variable when it is loaded."""
    command = [*command, *feeds(work, others([bars(work / "minutes.csv", 40, 1).name]))]
    document = plan(command)
    assert plan([*command, WORK_LIMIT, "auto"]) == document
    formula = document["formula"]
    # The report is not there yet, so its room counts too.
    own = str(formula["work_file_fixed_bytes"]
              + (formula["chart_bar_work_bytes"] + formula["chart_bar_report_bytes"]) * 6
              + formula["feed_bar_room_bytes"] * 40)
    for options, variable, wanted in (
            ([], None, ""), ([WORK_LIMIT, "auto"], None, own), ([], "auto", own), ([], str(GIB), str(GIB)),
            ([WORK_LIMIT, str(2 * GIB)], "auto", str(2 * GIB)), ([WORK_LIMIT, "auto"], str(GIB), own),
            ([WORK_LIMIT, "auto", LIMIT, "auto"], None, own)):
        settings = {"TEST_SCRIPT_ERROR": "1", **({WORK_VARIABLE: variable} if variable else {})}
        text = failure([*command, *options], 1, settings)[1]
        assert f"limit for work files: '{wanted}'" in text, (options, variable, wanted, text)


def limit_for_all_files(script, work, rows):
    """The limit counts every file of a run, also the lists that the program makes for the
    report: a run whose library alone stays under it still ends there."""
    command = [*script, "--ohlcv", long_prices(work / "minutes.csv", rows, 1), "--input-tf", "1", "--script-tf", "1"]
    settings, record = {"TEST_TRADE_STEP": "1"}, work / "run.memory"
    (library, every, _), closed, _ = left_in_files(command, work, rows, settings)
    figures = f"{closed} closed trades: {library} bytes in the library's files, {every} in all"
    # The program adds up its files again after less than 1 MiB, so one sum lies above the middle.
    assert every - library > 2 * MIB, f"NOT COMPARED: {figures}"
    limit = (library + every) // 2
    command += ["--spill-dir", work / "spill", LIMIT, str(plan(command, settings)["minimum_bytes"])]
    usual, code, _ = measured(command, work, settings)
    assert code == 0, usual[:2000]
    output, code, _ = measured([*command, WORK_LIMIT, str(limit), RECORD, record], work, settings)
    assert code == 1, f"exit {code} with a limit of {limit}; {figures}"
    told = json.loads(output)
    used = told["args"]["used"]
    print(f"{figures}; limit {limit}, used {used}", flush=True)
    assert told["error"] == f"the run's work files need more than their limit of {limit} bytes; raise {WORK_LIMIT}", told
    assert (told["code"], told["args"]) == ("run_resource_quota_exceeded", {
        "resource": "scratch_bytes", "stage": "assembly", "artifact": "json", "limit": limit, "used": used,
        "requested": told["args"]["requested"], "peak": used}), told
    assert limit < used <= limit + MIB, told
    assert recorded(record)["code"] == told["code"]
    assert measured([*command, WORK_LIMIT, str(every + 2 * MIB)], work, settings)[:2] == (usual, 0)


def memory_used_up(command, work, how):
    document = plan(command)
    limit, record = document["minimum_bytes"] + 16 * MIB, work / "run.memory"
    output, code, peak = measured([*command, LIMIT, str(limit), RECORD, record], work,
                                  {"TEST_FILL_MEMORY": how})
    print(f"{how}: limit {limit} peak {peak} distance {limit - peak} exit {code}", flush=True)
    told, line = json.loads(output), recorded(record)
    assert (code, told["code"], told["args"]) == (1, "out_of_memory", {}), told
    assert all(part in told["error"] for part in (str(limit), *PARTS)), told
    assert told["error"].endswith(ending(document)), (told, document)
    assert (line["limit_bytes"], line["trades"], line["code"]) == (limit, None, "out_of_memory"), line
    if compares_memory(f"highest use {peak} bytes, limit {limit} bytes"):
        assert max(peak, line["peak_bytes"]) <= limit, (peak, line)


def every_end(command, work):
    """The record never changes the report, and it tells how each run ended."""
    record = work / "run.memory"
    minute, five = bars(work / "minute.csv", 40, 1), bars(work / "five.csv", 8, 5)
    command = [*command, *feeds(work, {"symbols": {
        "TEST:A": {"feeds": {"1": minute.name, "5": five.name}}, "TEST:B": {"feeds": {"1": minute.name}}}})]
    alone, document = launch(command, 0, extra=FIXED_CLOCK), plan(command)
    for option, variable in (([RECORD, record], {}), ([], {RECORD_VARIABLE: str(record)})):
        record.write_text("an older run\n" * 99, encoding="utf-8")
        assert launch([*command, *option], 0, extra={**FIXED_CLOCK, **variable}) == alone, option
        line = recorded(record)
        peak, number = line["peak_bytes"], document["total_bytes"]
        assert peak > MIB, line
        if compares_memory(f"highest use {peak} bytes, number {number} bytes"):
            assert peak < number, line
        assert list(line.items()) == [
            ("version", 1), ("number_bytes", number), ("limit_bytes", None),
            ("peak_bytes", peak), ("chart_bars", 6), ("feed_bars", [48, 40]),
            ("trades", closed_trades(alone)),
            ("open_places", document["engine_parts"]["open_places"]), ("code", None)], line

    for extra, status, code, settings in (
            ([LIMIT, "1"], 1, "setting_rejected", {}), ([LIMIT, "64M"], 2, "run_request_invalid", {}),
            (["--ohlcv", work / "none.csv"], 1, "chart_bars_unreadable", {}),
            ([], 1, "strategy_runtime_error", {"TEST_SCRIPT_ERROR": "1"})):
        assert failure([*command, *extra, RECORD, record], status, settings)[0][0] == code, extra
        line = recorded(record)
        assert (line["trades"], line["code"]) == (None, code) and line["peak_bytes"] > MIB, line
    # Without the file no run starts.
    assert failure([*command, RECORD, work / "none" / "run.memory"], 2)[0] == USAGE


def started_by_the_image(runner, module, chart, work):
    """The variables reach the program through the image's start script. A plan needs no chart."""
    record = work / "run.memory"
    start = through_entrypoint(runner, module, chart, "", work)
    usual = {"PINEFORGE_AUX_SECURITY_INPUT_TF": ""}
    asked = {**usual, "PINEFORGE_MEMORY_PLAN": "1"}
    document = json.loads(start(0, settings=asked))
    limited = {**usual, **FIXED_CLOCK, VARIABLE: "auto", WORK_VARIABLE: "auto", RECORD_VARIABLE: str(record)}
    assert start(0, settings=limited) == start(0, settings={**usual, **FIXED_CLOCK})
    line = recorded(record)
    assert line["limit_bytes"] == line["number_bytes"] == document["total_bytes"], (line, document)
    (work / "box" / "in" / "ohlcv.csv").unlink()
    empty = json.loads(start(0, settings=asked))
    assert empty["bars"] == 0 and empty["formula"] == document["formula"], (empty, document)


def times(script, work):
    """By hand: what smaller stores cost in time, with ten other symbols."""
    chart = bars(work / "minutes.csv", 100_000, 1)
    files = [bars(work / f"s{i}.csv", 100_000, 1, 10 * (i + 1)).name for i in range(10)]
    command = [*script, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1", "--spill-dir", work,
               *feeds(work, others(files))]
    settings = {"TEST_OTHER_SYMBOLS": "10"}
    automatic = [LIMIT, "auto"]
    reports = set()
    for options in ([], automatic, *([*automatic, "--memory-limit", str(n * MIB)] for n in (8, 16, 32, 64))):
        document = plan([*command, *options], settings)
        runs = [timed([*command, *options], work, settings) for _ in range(5)]
        assert not any(code for _, code, _, _ in runs), runs[0][0][:2000]
        reports.update(output for output, *_ in runs)
        print(f"{' '.join(options) or 'no limit'}: number {document['total_bytes']} "
              f"stores {document['stores'] if options else 'as usual'} peak {max(run[2] for run in runs)} "
              f"{statistics.median(run[3] for run in runs):.3f} s", flush=True)
    assert len(reports) == 1


def run(case, runner, module, missing, work):
    chart = bars(work / "chart.csv", 6, 5)
    frames = ["--ohlcv", chart, "--input-tf", "5", "--script-tf", "5"]
    spill = ["--spill-dir", work]
    script = [runner, "--so", module]
    unspilled = [*script, *frames]
    command = [*unspilled, *spill]
    unknown = [runner, "--so", missing, *frames, *spill]
    record = [RECORD, work / "run.memory"]
    if case == "plan_bars":
        counted_bars(runner, command, work)
    elif case == "plan_only":
        nothing_runs(command, work)
    elif case == "plan_unknown":
        document = plan(unknown)
        assert document["program"] and document["engine"] is None, document
        assert document["stores"] is None and document["minimum_bytes"] is None, document
        # The files need no answer of the engine.
        number, files, *rest = totals(document)
        assert number is None and files > chart.stat().st_size and not any(rest), document
        assert document["open"] is None and document["formula"] is None, document
    elif case == "plan_sums":
        document = plan(command)
        assert document["engine"] is not None, "NOT COMPARED: the engine counted nothing"
        assert document["minimum_bytes"] == sum(document[part] for part in PARTS) \
            + document["engine_parts"]["smallest_stores"], document
        # A list of 100,000 numbers with twice the room, and its old block while it grows.
        lists = plan(command, {"TEST_LISTS": "1"})
        assert lists["engine_parts"]["lists"] == 3 * 800_000, lists
        assert lists["engine"] - document["engine"] == 3 * 800_000, lists
        # The script does not calculate a bar again, but this setting makes it do so. Then
        # a var list has a copy, and one to undo it.
        again = plan([*command, "--overrides", '{"calc_on_order_fills":"true"}'], {"TEST_LISTS": "1"})
        assert again["engine_parts"]["lists"] == 5 * 800_000, again
    elif case == "plan_refused":
        for extra in (["--bench"], ["--report-replay"], ["--metrics-only=auto"], ["--capabilities-json"],
                      ["--validate-window-only"]):
            assert failure([*unspilled, PLAN, *extra], 2)[0] == USAGE, extra
    elif case == "counts_grid":
        every_count(script, work)
    elif case == "jailed_grid":
        every_count([*script, *JAILED], work)
    elif case == "jailed_area":
        area_of_a_plan([*script, *JAILED], work)
    elif case == "jailed_small_area":
        area_too_small(unspilled, chart, work)
    elif case == "jailed_report":
        same_report_without_files([*unspilled, *feeds(work, others([bars(work / "minutes.csv", 40, 1).name]))], work)
    elif case == "counts_symbols":
        three_symbols(script, work)
    elif case == "counts_refused":
        counts_refused(script, chart, work)
    elif case == "number_starts":
        every_start(runner, module, chart, work)
    elif case == "number_settings":
        changed_settings(script)
    elif case == "number_targets":
        every_target(script, work)
    elif case == "limit_refused":
        for asked in ([LIMIT, str(GIB)], [WORK_LIMIT, "auto"], record):
            for extra in (["--bench"], ["--report-replay"], ["--metrics-only=auto"]):
                assert failure([*unspilled, *asked, *extra], 2)[0] == USAGE, (asked, extra)
        # The area of a jailed run has a size of its own.
        for asked, settings in (([WORK_LIMIT, "auto"], {}), ([WORK_LIMIT, str(GIB)], {}), ([], {WORK_VARIABLE: "auto"})):
            answer, text = failure([*unspilled, *JAILED, *asked], 2, settings)
            assert answer == USAGE and "area has a size of its own" in text, (asked, settings, text)
        # This starts no run, so there is nothing to limit.
        launch([*script, "--capabilities-json"], 0, extra={VARIABLE: "1", WORK_VARIABLE: "auto"})
    elif case == "limit_usage":
        for option, variable in ((LIMIT, VARIABLE), (WORK_LIMIT, WORK_VARIABLE)):
            for text in ("64M", "-1", str(1 << 64), "+1", " 1", "", "Auto"):
                assert failure([*command, f"{option}={text}"], 2)[0] == USAGE, (option, text)
                assert failure(command, 2, {variable: text})[0] == USAGE, (variable, text)
            assert failure([*command, option], 2)[0] == USAGE, option
    elif case == "limit_missing":
        for asked in ([LIMIT, str(GIB)], [LIMIT, "auto"], record):
            assert failure([*unknown, *asked], 1)[0] == \
                ("strategy_library_incompatible", {"reason": "setter_missing"}), asked
    elif case == "limit_parts":
        limit_parts(command)
    elif case == "limit_minimum":
        below_minimum(command, chart, work)
    elif case == "limit_at_once":
        refused_at_once(command, work)
    elif case in ("limit_throws", "limit_noexcept"):
        memory_used_up(command, work, case[len("limit_"):])
    elif case == "limit_files":
        limit_for_files(command, work)
    elif case == "limit_own_files":
        limit_for_all_files(script, work, 8_000)
    elif case == "limit_outputs":
        bars(chart, 20_000, 5)
        settings = {"PINEFORGE_TEST_DECLARED_SERIES": "8"}
        enough([*command, "--outputs"], work, settings, "20000 bars with 8 recorded series")
        # Each value is text in two work files and in the report.
        alone, series = (plan([*command, *extra], settings)["formula"] for extra in ([], ["--outputs"]))
        assert series["chart_bar_work_bytes"] - alone["chart_bar_work_bytes"] == 8 * 2 * 24, series
        assert series["chart_bar_report_bytes"] - alone["chart_bar_report_bytes"] == 8 * 24, series
        # A jailed run has the text of the report in memory.
        enough_with_area([*unspilled, "--outputs"], work, settings, "jailed, 20000 bars with 8 recorded series")
        alone, series = (plan([*unspilled, *JAILED, *extra], settings)["formula"] for extra in ([], ["--outputs"]))
        assert series["chart_bar_bytes"] - alone["chart_bar_bytes"] == 8 * 24, series
    elif case == "record":
        every_end(command, work)
    elif case == "entrypoint":
        started_by_the_image(runner, module, chart, work)
    elif case.startswith("trades_"):
        any_trades(command, chart, work, int(case.split("_")[1]))
    elif case.startswith("files_series_"):
        every_series(unspilled, chart, work, int(case.split("_")[2]))
    elif case.startswith("files_"):
        every_file(script, work, *map(int, case.split("_")[1:]))
    elif case.startswith("symbols_"):
        other_symbols(runner, module, work, *map(int, case.split("_")[1:]))
    elif case.startswith("jailed_symbols_"):
        other_symbols(runner, module, work, *map(int, case.split("_")[2:]), jailed=True)
    elif case.startswith("jailed_trades_"):
        area_for_trades(script, work, int(case.split("_")[2]))
    elif case == "times":
        times(script, work)
    else:
        raise ValueError(case)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
