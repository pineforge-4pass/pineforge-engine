# SPDX-License-Identifier: Apache-2.0
"""One memory limit for the whole batch process: counted before the run, kept during it."""
from concurrent.futures import ThreadPoolExecutor
import contextlib
import fcntl
import json
import os
from pathlib import Path
import re
import resource
import socket
import stat
import statistics
import subprocess
import sys
import tempfile
import time

from kept_pages import compares_memory, on_one_processor
from test_batch_aux_security import FEED, FRAME, HEADER, MINUTE, START, bar
from test_batch_memory_limit import FIXED_CLOCK, FLAG, RUN_JSON, SMALLEST, USAGE, ended, launch, through_entrypoint
from test_csv_read_memory import piped

PLAN = "--memory-plan"
LIMIT = "--process-memory-limit"
VARIABLE = "PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES"
WORK_LIMIT = "--work-file-limit"
WORK_VARIABLE = "PINEFORGE_WORK_FILE_LIMIT_BYTES"
CONTAINER = "--container-memory-limit"
CONTAINER_VARIABLE = "PINEFORGE_CONTAINER_MEMORY_LIMIT_BYTES"
TRADES = "--closed-trades"
TRADES_VARIABLE = "PINEFORGE_CLOSED_TRADES"
PLACE = "--work-files"
PLACE_VARIABLE = "PINEFORGE_WORK_FILES"
IN_MEMORY = [PLACE, "memory"]
# The program takes every folder for memory then, as in a container without a disk.
NO_DISK = {"PF_BATCH_TEST_NO_DISK": "1"}
RECORD = "--memory-record"
RECORD_VARIABLE = "PINEFORGE_MEMORY_RECORD"
INDEX = "--symbol-feeds"
MIB = 1 << 20
GIB = 1 << 30
BAR = 48  # pf_bar_t
CLOSE = 8  # the close time that every feed of an index has
PARTS = ("program", "bars", "reading", "engine", "arena", "outputs", "report", "spare")
# The number of a run has 48 MiB for the engine's stores and 16 that stay free for the script above
# the size from which on all that is counted has room in memory. A run needs far less to work in.
FREE, ROOM = 64 * MIB, 12 * MIB
FILES = ("work files of the engine", "all files at one moment", "report")
# Where only the plan knows the size of a container that holds the run.
ASK_THE_PLAN = "run the same command with --memory-plan: it names the size that holds this run"
# The tables of many orders and lots lie in the work file, and its pages count beside a limit.
UNJUDGED = "not judged before each walk over these tables gives back the pages behind it"
# The program that watches a run beside a report channel. It hands the report on when it is whole.
# It starts nothing until a host vouches for the run, and here attested_start.py does that.
CHANNEL = ["--report-channel", "supervised/v1"]
SUPERVISOR = [Path(__file__).resolve().parent / "report_channel" / "attested_start.py",
              Path(__file__).resolve().parents[1] / "docker" / "pineforge_report_supervise.py"]
# A jailed run writes no file: its work files lie in an area that its caller makes.
JAILED = ["--profile", "jailed"]
HIGH_WATER = "scratch_arena_high_water_bytes"
MODE = ("run_profile", "scratch_arena_jailed", "scratch_arena_bytes", HIGH_WATER)
# No file may grow under this start.
NO_FILES = ["/bin/sh", "-c", 'ulimit -f 0 && exec "$0" "$@"']
# Scripts that trade all the time: the settings of each, its pyramiding, and the bars from one closed trade
# to the next. The last one gives every lot a new name, and a run keeps them all.
TRADERS = {
    "one entry and its close": ({}, 1, 4),
    "eight exits named anew on every bar": ({"TEST_EXITS": "8"}, 1, 4),
    "ten open lots, each with an exit": (
        {"TEST_OPEN_LOTS": "10", "TEST_FILLING_BARS": "10", "TEST_LOT_EXITS": "1"}, 14, 1)}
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


def all_in_memory(document):
    """From this limit on all that the plan counts has room in memory, with the smallest stores.
    Below it the heap goes to a work file, and the pages of that file count beside the limit."""
    return document["total_bytes"] - FREE


def least(document):
    """The smallest limit of a run by hand: the program, its bars, the area of a closed run, the open
    files of recorded outputs, and a room to work in."""
    kept = sum(document[part] for part in ("program", "bars", "arena", "outputs"))
    return min(kept + ROOM, all_in_memory(document))


def failure(command, status, settings=()):
    document = json.loads(launch(command, status, extra=settings))
    return (document["code"], document["args"]), document["error"]


def timed(command, work, settings=()):
    """The output and exit code of a run, the most memory the system saw it use, and its time."""
    end = work / "end"
    with on_one_processor():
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


def by_sum(formula, chart, symbols=(), own=(), aux=0, size=None, trades=None, channel=False):
    """The number of a run, its files, both numbers of its container and the area of a
    jailed run, worked out by hand from the small file. `size`: that of the bar files,
    when they are not binary. `trades`: so many closed trades have room, or one for each bar.
    `channel`: the run stands beside a report channel, which keeps a copy of the report."""
    trades = chart if trades is None else trades
    # An auxiliary feed counts at least as many bars as the chart has.
    aux = max(aux, chart) if aux else 0
    feed = sum(symbols) + sum(own)
    n = formula["chart_bar_bytes"] * chart + formula["closed_trade_bytes"] * trades
    n += formula["feed_bar_bytes"] * sum(symbols)
    n += formula["own_feed_bar_bytes"] * sum(own)
    n += formula["aux_bar_bytes"] * aux
    n += formula["symbol_bytes"] * len(symbols)
    n += formula["feed_bytes"] * (len(symbols) + len(own))
    files = formula["bar_file_bytes"] * (chart + feed + aux) if size is None else size
    work = formula["chart_bar_work_bytes"] * chart + formula["closed_trade_work_bytes"] * trades
    work += formula["feed_bar_room_bytes"] * feed + formula["aux_bar_room_bytes"] * aux
    work += formula["live_work_bytes"]
    room = None
    if "scratch_area_least_bytes" in formula:
        room = max(formula["scratch_area_least_bytes"], whole_mib(formula["work_file_fixed_bytes"] + work))
        n += room
    else:
        files += work
    if channel or room is None:
        files += formula["chart_bar_report_bytes"] * chart
        files += formula["closed_trade_report_bytes"] * trades + formula["live_report_bytes"]
    n += n // formula["spare_divisor"]
    container = formula["container_fixed_bytes"] + n
    return (formula["fixed_bytes"] + n, files, whole_mib(container + files),
            whole_mib(container + (files if room else 0)), room)


def totals(document):
    return (*(document[key] for key in
              ("total_bytes", "files_bytes", "container_bytes", "container_disk_bytes")),
            document.get("scratch_area_bytes"))


def in_mib(size):
    """A size as the sentences about a container write it."""
    return f"{size // MIB} MiB ({size} bytes)"


def ending(document):
    """How both sentences about a limit end: what helps, and what was not counted in full."""
    places = "".join(f"; not counted in full: {names}" for names in document["open"].values())
    helps = "give the run a larger container" if "container_memory_limit" in document else f"raise {LIMIT}"
    return f"; {helps}{places}"


def size_to_order(document):
    """What the sentences about a container say of the one that holds the run."""
    held = "all that is counted of this run" if document["open"] else "this run whatever its orders do"
    return (f"of {in_mib(document['container_bytes'])} has room for {held}, with up to "
            f"{document['closed_trades']} closed trades")


def rooms(document, bar_files):
    """From a plan without the option: the smallest container in which all that is counted has room in
    the program, what each container without a disk keeps for neither share, with the small files, and
    the rooms that the plan has for the program and for its files."""
    files = document["files_bytes"] - bar_files
    kept = document["container_bytes"] - document["total_bytes"] - files
    return whole_mib(kept + all_in_memory(document)), kept, FREE, files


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
    # A report channel is counted for the container, and it is not opened. Expectation corrected:
    # 32 MiB -> 48 MiB, because docs/pages/memory-management.md now says that the plan counts
    # 48 MiB for the program that watches the run and the one that checks its rows.
    for size in ("container_bytes", "container_bytes_without_trades", "container_refused_below_bytes",
                 "container_disk_bytes"):
        document[size] += 48 * MIB
    document["formula"]["container_fixed_bytes"] += 48 * MIB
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
        "total_bytes", "files_bytes", "files_bytes_without_trades", "files_bytes_per_trade",
        "closed_trades", "trade_rows_returned", "container_bytes", "container_bytes_without_trades",
        "container_bytes_per_trade", "container_refused_below_bytes", "container_disk_bytes", *size], keys
    first = ["version", "fixed_bytes", "container_fixed_bytes", "bar_file_bytes", "work_file_fixed_bytes",
             *least, "chart_bar_work_bytes", "chart_bar_report_bytes", "closed_trade_work_bytes",
             "closed_trade_report_bytes", "feed_bar_room_bytes", "aux_bar_room_bytes",
             "live_work_bytes", "live_report_bytes"]
    assert list(small)[:len(first)] == first, small
    assert small["fixed_bytes"] % MIB == 0, small
    assert small["work_file_fixed_bytes"] == 4 * MIB, small
    # The shell and the system's pages, the small files and the library. Expectation corrected:
    # 12 MiB -> 12 MiB and the size of the library, because docs/pages/memory-management.md now
    # says that the files which the command names lie in the container too.
    assert small["container_fixed_bytes"] - small["fixed_bytes"] == \
        (8 + 4) * MIB + Path(script[2]).stat().st_size, small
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
        document = plan([*script, "--chart-bars", str(rows), *CHANNEL])
        wanted = by_sum(document["formula"], rows, channel=True)
        assert totals(document) == wanted, (rows, wanted, document)

    # Without a word each bar has room for one closed trade. The flag wins over its variable.
    chart = [*script, "--chart-bars", "200000"]
    none = plan([*chart, TRADES, "0"])
    for said, variable, trades in (([], None, 200_000), ([TRADES, "0"], "7", 0), ([TRADES, "600000"], None, 600_000),
                                   ([], "600000", 600_000)):
        document = plan([*chart, *said], {TRADES_VARIABLE: variable} if variable else {})
        assert document["closed_trades"] == trades and document["formula"] == small, (said, document)
        assert totals(document) == by_sum(small, 200_000, trades=trades), (said, document)
        # Each plan also says what a plan for no closed trade says, and what each trade adds to that.
        for size in ("files_bytes", "container_bytes"):
            assert document[f"{size}_without_trades"] == none[size], (said, size, document, none)
        assert document["files_bytes"] == none["files_bytes"] + trades * document["files_bytes_per_trade"], \
            (said, document, none)
        # A container has whole MiB. Below the least size of its area a closed run gets its trades for less.
        above = whole_mib(none["container_bytes"] + trades * document["container_bytes_per_trade"]) \
            - document["container_bytes"]
        assert above in (0, MIB) or least and above > 0, (said, above, document, none)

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
    # 4 MiB and 896 bytes for each bar and its closed trade, raised to whole MiB, and never under 128 MiB.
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
    # A number of closed trades stands beside the file, in a plan and in a run.
    for asked in ([], [PLAN]):
        for text in ("6x", "-1", str(1 << 31), ""):
            command = [*run, "--ohlcv", chart, *asked]
            assert failure([*command, f"{TRADES}={text}"], 2)[0] == USAGE, (asked, text)
            assert failure(command, 2, {TRADES_VARIABLE: text})[0] == USAGE, (asked, text)
        assert failure([*command, TRADES], 2)[0] == USAGE, asked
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
    smallest = sum(usual[part] for part in PARTS) + usual["engine_parts"]["smallest_stores"]
    # 48 MiB more for the stores and 16 that stay free for the script.
    assert usual["total_bytes"] == smallest + 64 * MIB, usual
    assert "process_memory_limit" not in usual, usual
    # Half of what lies above it goes to the engine's stores, and below it they have their smallest
    # sizes and 4 MiB. The variable is not read beside the flag.
    limit = smallest + 10_000_000
    document = plan([*command, LIMIT, str(limit)], {VARIABLE: "64M"})
    stores = document["engine_parts"]["smallest_stores"]
    assert document["process_memory_limit"] == limit, document
    assert document["stores"] == stores + 5_000_000, document
    # Expectation corrected: the smallest sizes alone -> 4 MiB more, because docs/pages/memory-management.md
    # now says so where memory can go to files. Elsewhere it is as before.
    least_of_all = [*command, LIMIT, str(usual["minimum_bytes"])]
    assert plan(least_of_all)["stores"] == stores + 4 * MIB, usual
    assert plan(least_of_all, {"PINEFORGE_HEAP_FILES": "off"})["stores"] == stores, usual
    assert document["total_bytes"] == usual["total_bytes"], document
    assert plan(command, {VARIABLE: str(limit)}) == document
    # The word stands for the number itself.
    automatic = plan([*command, LIMIT, "auto"], {VARIABLE: "64M"})
    assert automatic["process_memory_limit"] == usual["total_bytes"], automatic
    assert plan(command, {VARIABLE: "auto"}) == automatic
    # No more than 16 MiB stay free, and the stores never pass their usual sizes.
    wide = plan([*command, LIMIT, str(smallest + 100 * MIB)])
    assert wide["stores"] == stores + 84 * MIB, wide
    most = [plan([*command, LIMIT, str(limit)])["stores"] for limit in (8 * GIB, 16 * GIB)]
    assert most[0] == most[1] < GIB, most
    # Beside a limit for the stores the smaller number counts. One that is too small for them
    # counts as the smallest one.
    for given, own, used in ((1_000_000, 1_000_000, 1_000_000), (1, stores, stores),
                             (stores + 5_000_001, stores + 5_000_001, stores + 5_000_000)):
        capped = [*command, "--memory-limit", str(given)]
        document = plan(capped)
        others = sum(document[part] for part in PARTS)
        both = plan([*capped, LIMIT, str(others + stores + 10_000_000)])
        assert both["stores"] == used, both
        assert both["total_bytes"] == others + own + 16 * MIB, both
    # The number of the run has room for all of it.
    for size in (8, 16, 32, 64):
        both = plan([*command, LIMIT, "auto", "--memory-limit", str(size * MIB)])
        assert both["stores"] == size * MIB, both


def below_minimum(command, chart, work):
    """Only a limit without room for the program, its bars and 12 MiB is refused."""
    document = plan(command)
    smallest = least(document)
    # Expectation corrected: all that a run could need at the worst -> these three, because
    # docs/pages/memory-management.md now says that what finds no room goes to the disk.
    assert document["minimum_bytes"] == smallest < all_in_memory(document), document
    assert measured([*command, LIMIT, str(smallest)], work)[1] == 0
    # With a word in place of a price the bars can no longer be read.
    chart.write_bytes(chart.read_bytes().replace(b",100,", b",ten,", 1))
    assert failure([*command, LIMIT, str(smallest)], 1)[0][0] == "chart_bars_unreadable"
    answer, text = failure([*command, LIMIT, str(smallest - 1)], 1)
    assert answer == ("setting_rejected", {
        "input": "process_memory_limit", "reason": "value_below_minimum",
        "minimum_bytes": str(smallest)}), (answer, text)
    assert f": program {document['program']}, bars {document['bars']}, " in text, (text, document)
    assert text.endswith(f"room to work {ROOM}{ending(document)}"), (text, document)


def file_calls():
    """How often this program, and each one whose end it has seen, has read or written so far. The system
    counts it for a program and adds it to the count of the one that started it."""
    counts = dict(line.split(": ") for line in Path("/proc/self/io").read_text(encoding="utf-8").splitlines())
    return int(counts["syscr"]) + int(counts["syscw"])


def few_calls(script, work):
    """Over 8,000 bars a script that trades all the time goes to its files less than once for each trade, also
    at the smallest limit. The report stays the same, and of the plan's numbers only the stores' share is
    another. Where the program's memory can't go to files, or a number of the caller limits these, that is as
    before, so that no run ends for it."""
    chart, record, wrong = bars(work / "minutes.csv", 8_000, 1), work / "run.memory", []
    for name, (settings, lots, each) in TRADERS.items():
        unspilled = [*script, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1",
                     "--overrides", json.dumps({"pyramiding": str(lots)})]
        command = [*unspilled, "--spill-dir", work]

        def report_and_calls(start, *options):
            record.unlink(missing_ok=True)
            before = file_calls()
            text = launch([*start, *options, RECORD, record], 0, extra={**FIXED_CLOCK, **settings})
            calls = file_calls() - before
            # Memory of the program that goes to a file goes there once, each page by itself.
            pages = recorded(record).get("moved_bytes", 0) // os.sysconf("SC_PAGE_SIZE")
            return without(text, "elapsed_seconds"), calls - pages

        usual, (alone, free) = plan(command, settings), report_and_calls(command)
        trades, smallest = closed_trades(alone), usual["minimum_bytes"]
        assert trades > 8_000 // each - 20, f"NOT COMPARED: {name}: {trades} closed trades"
        for limit in (smallest, smallest * 11 // 10):
            text, calls = report_and_calls(command, LIMIT, str(limit))
            print(f"{name}, limit {limit}: {trades} trades, {calls} calls, {free} without a limit, "
                  f"{(calls - free) / trades:.3f} more for each trade", flush=True)
            if text != alone or calls - free >= trades:
                wrong.append((name, limit, text == alone, calls, free))
        limit = [LIMIT, str(smallest)]
        limited = plan([*command, *limit], settings)
        assert limited == {**usual, "stores": SMALLEST + 4 * MIB, "process_memory_limit": smallest}, (usual, limited)
        for start, options in ((command, [WORK_LIMIT, str(GIB)]), (unspilled, IN_MEMORY)):
            assert plan([*start, *limit, *options], settings)["stores"] == SMALLEST, options
            assert report_and_calls(start, *limit, *options)[0] == alone, options
    assert not wrong, wrong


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


def enough(command, work, settings, name, judged=True):
    """The smallest limit is enough, so is the program's own number, and no accepted
    limit changes the report. The record says the same as the plan. Returns the number.
    Without `judged` the highest use is only printed, and so it is where the heap goes to
    a file: the pages of that file count beside the limit."""
    unlimited, code, _, usual = timed(command, work, settings)
    assert code == 0 and (b'"outputs":{' in unlimited or closed_trades(unlimited)), \
        f"NOT COMPARED: {unlimited[:2000]!r}"
    document = plan(command, settings)
    whole, number = all_in_memory(document), document["total_bytes"]
    record = work / "run.memory"
    wrong = []
    for given in (document["minimum_bytes"], whole, whole + 16 * MIB, "auto"):
        limit = number if given == "auto" else given
        output, code, peak, seconds = timed([*command, LIMIT, str(given), RECORD, record],
                                            work, settings)
        line = recorded(record)
        same, counts = output == unlimited, judged and limit >= whole
        print(f"{name}: number {number} limit {limit}{' (auto)' if given == 'auto' else ''} "
              f"peak {peak} = {peak / number:.3f} of the number, distance {limit - peak}, "
              f"{'' if counts else UNJUDGED + ', '}{seconds:.3f} s, {usual:.3f} s without a limit, exit {code} "
              f"{'same report' if same else output[:500]}", flush=True)
        above = counts and compares_memory(f"highest use {peak} bytes, limit {limit} bytes") \
            and max(peak, line["peak_bytes"]) > limit
        well = not code and same and (line["trades"], line["code"]) == (closed_trades(output), None)
        if not well or above or (line["number_bytes"], line["limit_bytes"]) != (number, limit):
            wrong.append((given, line))
    assert not wrong, f"{name}: {wrong}"
    return number


def enough_with_area(command, work, settings, name):
    """The same for a jailed run with an area of the size that its plan names. What the area
    held counts on top of the program's own memory. Returns the most that it held."""
    command = [*command, *JAILED]
    document = plan(command, settings)
    smallest, number, size = all_in_memory(document), document["total_bytes"], document["scratch_area_bytes"]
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


def many_orders(script, work, count):
    """So many orders that wait and as many open lots, each with an exit of its own, all under
    names that the script makes while it runs. All of them stand after 100 bars, and on each of
    the last 20 one of each kind is renewed."""
    chart = bars(work / "minutes.csv", 120, 1)
    settings = {"TEST_WAITING_ORDERS": str(count), "TEST_OPEN_LOTS": str(count), "TEST_LOT_EXITS": "1"}
    command = [*script, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1", "--spill-dir", work,
               "--overrides", json.dumps({"pyramiding": str(count + 4)})]
    enough(command, work, settings, f"{count} waiting orders, open lots and exits")


def uncounted_orders(script, work):
    """20,000 orders that wait and 5,000 open lots, each with an exit: far more than the plan
    counts for calls that no setting limits. Their tables lie in the work file, and every
    accepted limit is enough. The pages of that file that one bar reads come on top of the
    limit, so the highest use is not judged."""
    chart = bars(work / "minutes.csv", 120, 1)
    settings = {"TEST_WAITING_ORDERS": "20000", "TEST_OPEN_LOTS": "5000", "TEST_LOT_EXITS": "1",
                "TEST_RAW_ORDERS": "1"}
    command = [*script, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1", "--spill-dir", work]
    words = plan(command, settings)["open"]["engine"]
    assert "open lots" in words and "waiting orders" in words, words
    enough(command, work, settings, "20000 waiting orders and 5000 open lots, not counted", judged=False)


def long_names(script, work, told, orders, lots, characters):
    """So many orders that wait and so many open lots, each with an exit, all under names of so
    many characters and with comments as long. Such texts have no file of their own. With the
    smallest total for the engine's stores the run goes on and gives the report of a run without
    one. So it does under every accepted limit for the whole program: where that has no room left
    these texts go to files with the rest of the heap.
    `told`: a setting says how many lots there can be."""
    chart = bars(work / "minutes.csv", 120, 1)
    settings = {"TEST_WAITING_ORDERS": str(orders), "TEST_OPEN_LOTS": str(lots), "TEST_LOT_EXITS": "1",
                "TEST_NAME_LENGTH": str(characters), **({} if told else {"TEST_RAW_ORDERS": "1"})}
    command = [*script, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1", "--spill-dir", work,
               *(["--overrides", json.dumps({"pyramiding": str(lots + 4)})] if told else [])]
    name =f"{orders} waiting orders and {lots} open lots{', told,' if told else ''} " \
           f"with names of {characters} characters"
    unlimited, code, highest, usual = timed(command, work, settings)
    assert code == 0 and closed_trades(unlimited), f"NOT COMPARED: {unlimited[:2000]!r}"
    print(f"{name}: peak {highest}, {usual:.3f} s without a limit", flush=True)
    # Expectation corrected: out_of_memory at the end of the bar -> the same report, because
    # docs/pages/memory-management.md now says that long names of many orders end no run.
    output, code, peak, seconds = timed([*command, FLAG, str(SMALLEST)], work, settings)
    print(f"{name}: with the smallest total for the stores peak {peak}, {seconds:.3f} s", flush=True)
    assert code == 0 and output == unlimited, f"{name}, {FLAG} {SMALLEST}: exit {code}, {output[:2000]!r}"
    # Expectation corrected: out_of_memory where the program had no room for them -> the same report, because
    # docs/pages/memory-management.md now says that at a limit for the whole program they go to files too.
    enough(command, work, settings, name, judged=False)


def long_prices(path, count, minutes):
    """Bars whose prices have as many digits as a price can have, so that no row is longer."""
    path.write_text(HEADER + "".join(bar(START + i * minutes * MINUTE, 100 + i % 977 / 7)
                                     for i in range(count)), encoding="utf-8")
    return path


def on_disk(processes, spill, settings=()):
    """What the work files of a run take now: those that the engine writes, and the lists
    that the program makes for the report. Each file counts once, also without a name."""
    engine, lists = {}, {}
    # A test that stands for a container without a disk runs on a machine that has one. Where its
    # heap goes to files there, that would stay memory of the program in such a container.
    no_disk = "PF_BATCH_TEST_NO_DISK" in settings
    opened = [Path(f"/proc/{process}/fd") for process in processes]
    for folder in (*opened, spill, *spill.glob("pf-supervised-sink-*")):
        try:
            for entry in folder.iterdir():
                try:
                    name = os.readlink(entry) if entry.is_symlink() else ""
                    file = entry.stat()
                except FileNotFoundError:
                    continue  # closed or removed since
                if (not stat.S_ISREG(file.st_mode) or name.startswith("/memfd:")
                        or no_disk and "/pineforge-heap-" in name):
                    continue  # the peak of the process counts what is no file
                if folder not in opened or not file.st_nlink:
                    kind = lists if "/pineforge-batch-" in name and not file.st_nlink else engine
                    kind[file.st_dev, file.st_ino] = file.st_blocks * 512
        except (FileNotFoundError, PermissionError, ProcessLookupError):
            pass  # the process has just ended, perhaps while its folder was looked up
    return sum(engine.values()), sum(lists.values())


def watched(command, work, settings, kept=0):
    """The output of a run that goes to a file, behind so many bytes that the file has already,
    its exit code, the most that the engine's files took and the most that all files took at once."""
    spill, report, errors = work / "spill", work / "report.json", work / "errors.txt"
    spill.mkdir(exist_ok=True)
    report.write_bytes(b" " * kept)
    env = {key: value for key, value in os.environ.items() if not key.startswith(("PINEFORGE_", "PF_"))}
    most = at_once = 0
    with report.open("ab") as output, errors.open("wb") as said:
        process = subprocess.Popen([*command, "--spill-dir", spill], stdout=output, stderr=said,
                                   env={**env, **settings})
        while process.poll() is None:
            engine, lists = on_disk([process.pid], spill, settings)
            most = max(most, engine)
            at_once = max(at_once, engine + lists + report.stat().st_blocks * 512)
            time.sleep(0.001)
    at_once = max(at_once, report.stat().st_blocks * 512)
    text = report.read_bytes()[kept:]
    if process.returncode:
        print(f"exit {process.returncode}: {text[:2000]!r} {errors.read_bytes()[-2000:]!r}", flush=True)
    return text, process.returncode, most, at_once


def beside_a_channel(command, work, settings, folder=True):
    """A run beside a report channel: its report, its rows, what the channel tells of the run, and
    the most that all files took at once. The channel's own files lie in the same folder, unless
    the run gets none."""
    spill, attempt = work / "spill", os.urandom(16).hex()
    spill.mkdir(exist_ok=True)
    env = {key: value for key, value in os.environ.items() if not key.startswith(("PINEFORGE_", "PF_"))}
    ours, status = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
    rows, sink = os.pipe()
    given, options = [], [*CHANNEL, "--attempt-id", attempt]
    for option, end in (("--terminal-status-fd", status.detach()), ("--report-sink-fd", sink)):
        # The number 5 belongs to a scratch area, so the channel refuses it.
        given.append(fcntl.fcntl(end, fcntl.F_DUPFD_CLOEXEC, 10))
        os.close(end)
        options += [option, str(given[-1])]
    most, programs = 0, set()
    with ours, open(rows, "rb") as written, ThreadPoolExecutor() as pool, subprocess.Popen(
            [sys.executable, "-B", *SUPERVISOR, *options, "--", *command, *(["--spill-dir", spill] if folder else [])],
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE, pass_fds=given,
            env={**env, **FIXED_CLOCK, "PF_REPORT_TEST_ATTESTATION": "{}", "TMPDIR": str(spill),
                 **settings}) as channel:
        for end in given:
            os.close(end)
        texts = [pool.submit(end.read) for end in (channel.stdout, written, channel.stderr)]
        programs.add(channel.pid)
        while channel.poll() is None:
            with contextlib.suppress(OSError):  # it has just ended
                children = Path(f"/proc/{channel.pid}/task/{channel.pid}/children").read_text()
                programs.update(map(int, children.split()))
            most = max(most, sum(on_disk(programs, spill, settings)))
            time.sleep(0.001)
        report, rows, errors = (text.result() for text in texts)
        told = ours.recv(65537)
    assert told, (channel.returncode, report[:2000], errors[-2000:])
    print(f"{len(programs)} programs, report {len(report)}, rows {len(rows)}, most in files {most}: "
          f"{report[:500]!r} {errors[-500:]!r}", flush=True)
    return report, rows, json.loads(told), most


def left_in_files(command, work, rows, settings, symbols=0, names=0):
    """The most that these three take in one run, its closed trades, and whether all of it
    stays in the room that the plan has. `names`: so much of the room of a trade is only there
    because the library does not say how long its names are, and it does not count here."""
    document = plan(command, settings)
    # With its smallest stores the engine keeps the least in memory. The heap stays there too, because
    # its own file, which can take 8 MiB of the disk for a moment, is none of these three.
    text, code, most, at_once = watched([*command, LIMIT, str(all_in_memory(document))], work,
                                        {**settings, "PINEFORGE_HEAP_FILES": "off"})
    assert code == 0 and most, (code, most, text[:2000])
    formula, trades, closed = document["formula"], document["closed_trades"], closed_trades(text)
    room = 4 * MIB + formula["chart_bar_work_bytes"] * rows + (formula["closed_trade_work_bytes"] - names) * trades \
        + formula["feed_bar_room_bytes"] * rows * symbols
    report_room = formula["chart_bar_report_bytes"] * rows + formula["closed_trade_report_bytes"] * trades
    sizes, rooms = (most, at_once, len(text)), (room, room + report_room, report_room)
    print(f"{rows} bars, {closed} closed trades, {symbols} other symbols: " + "; ".join(
        f"{name} {size} of {its_room}, {size / rows:.1f} for each bar"
        for name, size, its_room in zip(FILES, sizes, rooms)), flush=True)
    return sizes, closed, all(size <= its_room for size, its_room in zip(sizes, rooms))


def every_file(script, work, rows, symbols):
    """What one bar, one closed trade and one bar of another symbol leave in files. The engine
    keeps the rows of all closed trades, unless the script says that it never reads them."""
    chart = long_prices(work / "minutes.csv", rows, 1)
    command = [*script, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1",
               "--overrides", '{"commission_value":"0.03"}']
    runs = [left_in_files(command, work, rows, {"TEST_TRADE_STEP": str(step)}) for step in (rows // 2, 10, 1)]
    runs.append(left_in_files([*command, *feeds(work, others([chart.name] * symbols))], work, rows,
                              {"TEST_TRADE_STEP": str(rows // 2), "TEST_OTHER_SYMBOLS": str(symbols)}, symbols))
    runs.append(left_in_files(command, work, rows, {"TEST_TRADE_STEP": "1", "TEST_NEVER_READS_TRADES": "1"}))
    # The first order fills on the second bar, and the last trade is open at the end.
    assert [closed for _, closed, _ in runs] == [2, rows // 10, rows - 2, 2, rows - 2], runs
    few, _, every, more, returned = [sizes for sizes, *_ in runs]
    for i, name in enumerate(FILES):
        print(f"{name}: {few[i] / rows:.1f} for each bar, {(every[i] - few[i]) / (rows - 4):.1f} for each "
              f"closed trade, {(returned[i] - few[i]) / (rows - 4):.1f} when the script never reads them, "
              f"{(more[i] - few[i]) / (symbols * rows):.1f} for each bar of another symbol", flush=True)
    assert all(fits for *_, fits in runs), "more in files than the plan has room for"
    # Up to a MiB of these rows waits before it goes back.
    assert every[0] - returned[0] > MIB, (every, returned)


def every_series(command, chart, work, rows):
    """By hand: what one recorded value leaves in files."""
    long_prices(chart, rows, 5)
    runs = [left_in_files([*command, "--outputs"], work, rows, {"PINEFORGE_TEST_DECLARED_SERIES": str(count)})
            for count in (1, 9)]
    one, nine = [sizes for sizes, *_ in runs]
    for i, name in enumerate(FILES):
        print(f"{name}: {(nine[i] - one[i]) / (8 * rows):.1f} for each recorded value", flush=True)
    assert all(fits for *_, fits in runs), "more in files than the plan has room for"


def all_at_once(script, chart, count):
    """A run with so many orders, open lots and exits at one moment, which is all that its settings
    allow, and its environment. Every order and every exit has its turn on one bar."""
    prices = [100] * 3 + [110] * 9 + [50] * 108
    chart.write_text(HEADER + "".join(bar(START + i * MINUTE, price) for i, price in enumerate(prices)),
                     encoding="utf-8")
    # The exit counts beside the orders.
    return [*script, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1",
            "--overrides", json.dumps({"max_unfilled_orders": str(count + 1)})], {"TEST_ORDERS": str(count)}


def live_files(script, work, count):
    """The files of a run with so many orders, open lots and exits at once stay in the room that the
    plan has for them, and they take at least a quarter of what it counts for the three. It counts a
    run that gives each call new words again and again, and lists that have all just doubled."""
    chart = work / "minutes.csv"
    command, settings = all_at_once(script, chart, count)
    document = plan(command, settings)
    formula = document["formula"]
    living = formula["live_work_bytes"] + formula["live_report_bytes"]
    room = formula["work_file_fixed_bytes"] + document["files_bytes"] - chart.stat().st_size
    # With its smallest stores the engine keeps the least in memory.
    text, code, _, most = watched([*command, FLAG, str(SMALLEST), LIMIT, str(all_in_memory(document)),
                                   WORK_LIMIT, "auto"], work, settings)
    figures = f"{count} orders, lots and exits: {most} bytes in files, counted {living}, {most / living:.2f} of it"
    print(figures, flush=True)
    assert code == 0 and closed_trades(text) == count, (figures, text[:2000])
    assert living / 4 <= most <= room, figures


def given_to_a_disk(start):
    """What this start answers, and the blocks that it gave to a disk. The system counts them for
    each program and adds them to the one that started it. It counts none for a file in memory."""
    before = resource.getrusage(resource.RUSAGE_CHILDREN).ru_oublock
    answer = start()
    return answer, resource.getrusage(resource.RUSAGE_CHILDREN).ru_oublock - before


def memory_files(script, work, count):
    """With its files in memory a run gives no block to a disk: neither for what the engine moves
    out of the program, nor for the lists of the report. The report stays the same."""
    command, settings = all_at_once(script, work / "minutes.csv", count)

    def ended(*options, **extra):
        text, blocks = given_to_a_disk(
            lambda: launch([*command, *options], 0, extra={**FIXED_CLOCK, **settings, **extra}))
        return without(text, "elapsed_seconds"), blocks

    # With the smallest stores the engine needs a file too. The replay has one more on each side.
    for run in ([FLAG, str(SMALLEST)], [FLAG, str(SMALLEST), "--report-replay"]):
        usual, blocks = ended(*run)
        assert blocks, "NOT COMPARED: the run gives no block to a disk by itself"
        for options, extra in (([*run, *IN_MEMORY], {}), (run, {PLACE_VARIABLE: "memory"})):
            text, more = ended(*options, **extra)
            print(f"{options[2:]} {extra}: {more} blocks, on a disk {blocks}", flush=True)
            assert more == 0 and text == usual, (options, extra, more)
    # The flag wins.
    assert ended(*run, PLACE, "disk", **{PLACE_VARIABLE: "memory"})[1]
    # A container of the usual size has room for all of it, so the plan has no second size.
    usual, asked = plan(command, settings), plan([*command, *IN_MEMORY], settings)
    assert usual["container_disk_bytes"] < usual["container_bytes"] == asked["container_disk_bytes"], (usual, asked)
    assert {**asked, "container_disk_bytes": usual["container_disk_bytes"]} == usual, (usual, asked)
    plain, inside = ended(), ended(*IN_MEMORY, CONTAINER, str(asked["container_bytes"]))
    assert inside == (plain[0], 0), inside[1]


def memory_files_channel(script, work, count):
    """Nor does the program that watches a report channel, with its copy of the report and of the rows."""
    command, settings = all_at_once(script, work / "minutes.csv", count)
    command += [FLAG, str(SMALLEST)]
    (*usual, _, _), blocks = given_to_a_disk(lambda: beside_a_channel(command, work, settings))
    assert blocks, "NOT COMPARED: the run gives no block to a disk by itself"
    settings[PLACE_VARIABLE] = "memory"
    (*asked, _, _), more = given_to_a_disk(lambda: beside_a_channel(command, work, settings, folder=False))
    # The program that ships reads no clock from a test.
    usual[0], asked[0] = (without(report, "elapsed_seconds") for report in (usual[0], asked[0]))
    assert asked == usual and more == 0, (more, blocks)


def memory_files_refused(command, work):
    """What cannot go together with files in memory is refused before the run."""
    for options, settings, told in (
            ([f"{PLACE}=tmp"], {}, "disk or memory"), ([f"{PLACE}="], {}, "disk or memory"),
            ([], {PLACE_VARIABLE: "Memory"}, "disk or memory"), ([PLACE], {}, PLACE),
            ([*IN_MEMORY, "--spill-dir", work], {}, "files in memory are in no folder"),
            (["--spill-dir", work], {PLACE_VARIABLE: "memory"}, "files in memory are in no folder"),
            (IN_MEMORY, {"PF_RUN_QUOTA_MODE": "managed"}, "a quota of the host")):
        answer, text = failure([*command, *options], 2, settings)
        assert answer == USAGE and told in text, (options, settings, answer, text)


def many_trades(script, work, trades):
    """Three closed trades for each bar need more files than a plan with room for one has counted. The run
    goes on, its report is the same, and one line on the error output names the option. With their
    number the run stays inside its room, and nobody says anything."""
    rows, settings, errors = trades // 3 + 1, {"TEST_LOTS": "12"}, work / "errors.txt"
    chart = long_prices(work / "minutes.csv", rows, 1)
    command = [*script, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1",
               "--overrides", '{"commission_value":"0.03","pyramiding":"12"}']
    document = plan(command, settings)
    room = document["formula"]["work_file_fixed_bytes"] + document["files_bytes"] - chart.stat().st_size
    usual, code, _, _ = watched(command, work, settings)
    assert code == 0 and closed_trades(usual) == trades, (code, usual[:2000])
    # Expectation corrected: the run ends with run_resource_quota_exceeded -> it goes on, because
    # docs/pages/memory-management.md now says that this number ends no run.
    text, code, _, _ = watched([*command, WORK_LIMIT, "auto", LIMIT, str(all_in_memory(document))], work, settings)
    said = errors.read_text(encoding="utf-8")
    assert code == 0 and without(text, "elapsed_seconds") == without(usual, "elapsed_seconds"), (code, text[:2000])
    told = re.search(r": the files of this run take \d+ MiB \((\d+) bytes\), and its plan had room for \d+ MiB "
                     rf"\({room} bytes\)\. The plan reckoned with {rows} closed trades, and the run made {trades}: "
                     rf"name their number with {TRADES}\.\n", said)
    assert told and int(told[1]) > room, (room, said)
    _, closed, fits = left_in_files([*command, WORK_LIMIT, "auto", TRADES, str(trades)], work, rows, settings)
    assert closed == trades and fits, (closed, "more in files than the plan has room for")
    assert "the files of this run" not in errors.read_text(encoding="utf-8")


def made_requests(script, work, rows):
    """A script that makes 21 requests as it runs keeps to the files that its plan names, and without
    a disk to the size of the container, because a request leaves nothing for a bar gone by."""
    command = [*script, "--ohlcv", long_prices(work / "quarters.csv", rows, 15), "--input-tf", "15",
               "--script-tf", "15"]
    limits = ([], [LIMIT, "auto", WORK_LIMIT, "auto"],
              [*IN_MEMORY, CONTAINER, str(plan(command)["container_bytes"])])
    usual, *held = (without(launch([*command, *options], 0, extra=FIXED_CLOCK), "elapsed_seconds")
                    for options in limits)
    assert closed_trades(usual) == rows // 1000, f"NOT COMPARED: {closed_trades(usual)} closed trades"
    assert held == [usual, usual], "another report"


def limit_for_files(command, work):
    """The strategy library finds a plain number in the variable when it is loaded. With auto it finds
    none: that number is only compared with what the run has in its files."""
    assert plan([*command, WORK_LIMIT, "auto"]) == plan(command)
    # Expectation corrected: the number of the plan -> none with auto, because
    # docs/pages/memory-management.md now says that this number ends no run.
    for options, variable, wanted in (
            ([], None, ""), ([WORK_LIMIT, "auto"], None, ""), ([], "auto", ""), ([], str(GIB), str(GIB)),
            ([WORK_LIMIT, str(2 * GIB)], "auto", str(2 * GIB)), ([WORK_LIMIT, "auto"], str(GIB), ""),
            ([WORK_LIMIT, "auto", LIMIT, "auto"], None, "")):
        settings = {"TEST_SCRIPT_ERROR": "1", **({WORK_VARIABLE: variable} if variable else {})}
        text = failure([*command, *options], 1, settings)[1]
        assert f"limit for work files: '{wanted}'" in text, (options, variable, wanted, text)


def told(command, status=0, settings=(), given=None):
    """All that a run says, without the time that it took. A plan reads no clock."""
    clock = {} if PLAN in command else FIXED_CLOCK
    run = ended(command, status, extra={**clock, **dict(settings)}, given=given)
    return re.sub(rb'"elapsed_seconds":[^,}]*', b"", run.stdout), run.stderr


def bars_from_pipes(script, work):
    """Bars from a pipe can be read only once, and a run that counts them reads them twice, so it puts them
    into a file first. With each of these options a run with three pipes gives the report of one without any,
    and the plan has the numbers of the same three files. A pipe that breaks off in the middle of a line, and
    one that is empty, end the run as they do without a limit."""
    command = [*script, "--input-tf", "5", "--script-tf", "5", "--spill-dir", work, "--ohlcv"]
    five, minute, other = (bars(work / f"{name}.csv", count, minutes) for name, count, minutes in (
        ("five", 400, 5), ("minute", 2_000, 1), ("other", 2_000, 1)))
    settings, chart = {"TEST_OTHER_SYMBOLS": "1", "TEST_DAILY_REQUEST": "1"}, five.read_bytes()

    def three(first, second, third, *options, given=None):
        return told([*command, first, FEED, second, FRAME, "1", *feeds(work, others([third.name])), *options],
                    settings=settings, given=given)

    def through_pipes(*options):
        with piped(minute) as second, piped(other) as third:
            return three("/dev/stdin", second, third, *options, given=chart)

    report, said = three(five, minute, other)
    assert closed_trades(report), f"NOT COMPARED: {report[:2000]}"
    alone, record = (report.replace(str(five).encode(), b"/dev/stdin"), said), work / "run.memory"
    assert through_pipes() == alone
    document = json.loads(three(five, minute, other, PLAN)[0])
    assert json.loads(through_pipes(PLAN)[0]) == document
    # Expectation corrected: beside --work-file-limit auto a line says that nobody can compare the files of
    # such a run with a plan -> no line, because docs/pages/memory-management.md now says that the bars go
    # into a file first.
    for options in ([LIMIT, "auto"], [LIMIT, str(document["minimum_bytes"])], [RECORD, record],
                    [CONTAINER, str(document["container_disk_bytes"])], [WORK_LIMIT, "auto"]):
        assert through_pipes(*options) == alone, options
    line = recorded(record)
    assert (line["chart_bars"], line["feed_bars"], line["code"]) == (400, [2_000], None), line
    # The first cut leaves the last line with its time alone.
    for cut in (chart[:-20], b""):
        plain, limited = (told([*command, "/dev/stdin", *options], 1, given=cut) for options in ([], [LIMIT, "auto"]))
        assert limited == plain, (cut[-60:], plain, limited)


def file_of_a_pipe(script, work, program, refused):
    """The bars of a pipe lie in a file of the run until all bars are loaded: when the script begins, the disk
    has that room back. The file counts in the limit for work files. A disk that is full before the pipe is at
    its end ends the run: the bars that it has by then never pass for all. Where the files of a run lie on no
    disk the pipe is refused as before, and a run that only compares its files goes on and says why it can't."""
    command = [*script, "--input-tf", "1", "--script-tf", "1"]
    few, many = bars(work / "few.csv", 400, 1).read_bytes(), bars(work / "many.csv", 200_000, 1)
    spill, piece = ["--spill-dir", work], many.read_bytes()

    def failed(given, *options, source="/dev/stdin", settings=(), start=()):
        document = json.loads(told([*start, *command, "--ohlcv", source, *options], 1, settings, given)[0])
        return (document["code"], document["args"]), document["error"]

    places = [(IN_MEMORY, {}), (JAILED, {})]
    if program == "pineforge-run":  # a test can tell this one that a folder is memory
        places.append((spill, NO_DISK))
    for place, settings in places:
        for asked in ([PLAN], [LIMIT, "auto"]):
            assert failed(few, *place, *asked, settings=settings) == (USAGE, refused), (place, settings, asked)
    said = told([*command, "--ohlcv", "/dev/stdin", *IN_MEMORY, WORK_LIMIT, "auto"], given=few)[1].decode()
    assert (f"{program}: the files of this run can't be compared with a plan, because "
            f"{refused.removeprefix('error: ')}") in said.splitlines(), said

    limit = 2 * MIB
    (code, args), text = failed(piece, *spill, LIMIT, "auto", WORK_LIMIT, str(limit))
    assert text == f"the run's work files need more than their limit of {limit} bytes; raise {WORK_LIMIT}", text
    assert (code, args) == ("run_resource_quota_exceeded", {
        "resource": "scratch_bytes", "stage": "admission", "artifact": "spool", "limit": limit,
        "used": args["used"], "requested": args["requested"], "peak": args["used"]}), args
    assert limit < args["used"] <= limit + MIB, args

    small = ["/bin/sh", "-c", 'ulimit -f 8192 && exec "$0" "$@"']  # no file above 4 MiB, in blocks of 512 bytes
    for asked in ([PLAN], [LIMIT, "auto"], [WORK_LIMIT, "auto"]):
        assert failed(piece, *spill, PLACE, "disk", *asked, start=small) == (
            ("chart_bars_unreadable", {"reason": "io"}),
            f"--ohlcv: /dev/stdin: its bars can't be kept in a file in {work}: File too large"), asked

    held = [int(re.search(r"begins with (\d+) bytes in files without a name", failed(
        given, *spill, LIMIT, "auto", source=source, settings={"TEST_OPEN_FILES": "1"})[1])[1])
        for source, given in ((many, None), ("/dev/stdin", piece))]
    print(f"files without a name at the first bar, with the bars from a file and from a pipe: {held}", flush=True)
    assert held[0] + MIB < len(piece), f"NOT COMPARED: the run itself has {held[0]} bytes in such files"
    assert held[1] < held[0] + MIB, held


def long_lines(script, work):
    """A line of a CSV file can have any length: here a column has a name of 100 KiB, or the file has 40,000
    columns, which are empty in each row. The plan counts eight bytes for each byte above 64 KiB, and all else in
    it stays. At the smallest limit too the report is that of a run without one, from the file and from a pipe."""
    command = [*script, "--input-tf", "5", "--script-tf", "5", "--spill-dir", work, "--ohlcv"]
    short = bars(work / "short.csv", 50, 5)
    head, _, rows = short.read_bytes().partition(b"\n")
    usual = plan([*command, short])
    for name, more in (("column", b"," + b"x" * (100 * 1024)),
                       ("columns", b"".join(b",%020d" % number for number in range(40_000)))):
        chart = work / f"{name}.csv"
        chart.write_bytes(head + more + b"\n" + rows.replace(b"\n", b"," * more.count(b",") + b"\n"))
        document = plan([*command, chart])
        assert document["reading"] - usual["reading"] == 8 * (len(head + more) - 64 * 1024), (name, document, usual)
        assert all(document[part] == usual[part] for part in PARTS if part not in ("reading", "spare")), \
            (name, document, usual)
        report, said = told([*command, chart])
        assert closed_trades(report), f"NOT COMPARED: {report[:2000]}"
        for limit in ("auto", str(document["minimum_bytes"])):
            assert told([*command, chart, LIMIT, limit]) == (report, said), (name, limit)
            assert told([*command, "/dev/stdin", LIMIT, limit], given=chart.read_bytes()) == \
                (report.replace(str(chart).encode(), b"/dev/stdin"), said), (name, limit)


def limit_for_all_files(script, work, rows):
    """The limit counts every file of a run, also the lists that the program makes for the
    report: a run whose library alone stays under it still ends there."""
    command = [*script, "--ohlcv", long_prices(work / "minutes.csv", rows, 1), "--input-tf", "1", "--script-tf", "1"]
    settings, record = {"TEST_TRADE_STEP": "1"}, work / "run.memory"
    for _ in range(5):  # on a busy machine a run can pass the moment at which all of them lie there unseen
        (library, every, _), closed, _ = left_in_files(command, work, rows, settings)
        if every - library > 4 * MIB:
            break
    figures = f"{closed} closed trades: {library} bytes in the library's files, {every} in all"
    # The program adds up its files again after less than 1 MiB, so one sum lies above the middle.
    assert every - library > 2 * MIB, f"NOT COMPARED: {figures}"
    limit = (library + every) // 2
    command += ["--spill-dir", work / "spill", LIMIT, str(all_in_memory(plan(command, settings)))]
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


def container_shares(script, work):
    """A container without a disk is shared out to the last byte. At the size that the plan names both
    shares are the numbers that the program works out itself, and a larger container takes from neither.
    Beside a report channel the share for files has two parts: one is for its copy of the report."""
    # A short chart leaves little in files, a long one more than the program's room.
    for rows, channel in ((6, []), (1_000_000, []), (6, CHANNEL), (1_000_000, CHANNEL)):
        command = [*script, "--chart-bars", str(rows), *channel]
        usual, parts = plan(command), {}
        assert not {"container_memory_limit", "work_file_limit", "report_channel_limit"} & set(usual), usual
        smallest, kept, program, files = rooms(usual, rows * BAR)
        around, first = usual["container_bytes"], whole_mib(kept + least(usual))
        # Expectation corrected: refused below `smallest` -> below the program, its bars and 12 MiB,
        # because docs/pages/memory-management.md now says that no run is refused for what it could
        # need at the worst.
        assert usual["container_refused_below_bytes"] == first < smallest, (first, smallest, usual)

        def shares(size):
            document = plan([*command, CONTAINER, str(size)], NO_DISK)
            assert document["container_memory_limit"] == size, document
            assert ("report_channel_limit" in document) == bool(channel), document
            parts[size] = document["work_file_limit"], document.get("report_channel_limit", 0)
            both = document["process_memory_limit"], sum(parts[size])
            # The small files stand in what is kept and in the share for files.
            assert kept - 4 * MIB + sum(both) == size, (rows, size, both, usual)
            assert both[0] >= min(all_in_memory(usual), size - kept) and both[1] >= 4 * MIB, \
                (rows, size, both, usual)
            for key in ("minimum_bytes", "total_bytes", "files_bytes", "container_bytes",
                        "container_bytes_without_trades", "container_refused_below_bytes", "formula"):
                assert document[key] == usual[key], (key, document, usual)
            return both

        wanted = (plan([*command, LIMIT, "auto"])["process_memory_limit"], 4 * MIB + files)
        small, half, whole, more, far = (
            shares(size) for size in (smallest, (smallest + around) // 2, around, around + 10_000_001, 8 * around))
        assert whole == wanted, (rows, whole, wanted)
        # In the smallest one the program has all that is left, and the files have the small files' room.
        assert shares(first) == (first - kept, 4 * MIB), (first, usual)
        # Below that size the program never gets more than its room, and the files not more than theirs.
        assert all(share <= most for both in (small, half) for share, most in zip(both, wanted)), (small, half, wanted)
        # Above it both get half of what is left over.
        assert [share - usually for share, usually in zip(more, wanted)] == [5_000_000, 5_000_001], (more, wanted)
        assert far[1] - wanted[1] == -(-7 * around // 2), (far, wanted)
        steps = [shares(around + step * MIB) for step in range(-3, 4)]
        for one, next_one in zip(steps, steps[1:]):
            assert all(before <= after for before, after in zip(one, next_one)), (rows, steps)
        if channel:
            # The copy has the room of a report with a trade on every bar, and each part has half
            # of the small files.
            sizes = usual["formula"]
            copy = 2 * MIB + sizes["live_report_bytes"] + rows * (
                sizes["chart_bar_report_bytes"] + sizes["closed_trade_report_bytes"])
            assert parts[around] == (wanted[1] - copy, copy), (rows, parts, wanted, copy)
            ordered = [parts[size] for size in sorted(parts)]
            assert min(ordered[0]) >= 2 * MIB, (rows, ordered)
            for one, next_one in zip(ordered, ordered[1:]):
                assert all(before <= after for before, after in zip(one, next_one)), (rows, ordered)


def container_files(script, chart, work):
    """What the command names lies in the container: a larger library, or a source, needs a larger one."""
    command = [*script, "--ohlcv", chart, "--spill-dir", work]
    library, source = work / "library.so", work / "strategy.cpp"
    library.write_bytes(Path(script[2]).read_bytes())
    source.write_bytes(b"/" * MIB)

    def smallest(*extra):
        return int(failure([*command, "--so", library, *extra, CONTAINER, "1"], 1)[0][1]["minimum_bytes"])

    before = smallest()
    assert smallest("--generated-cpp", source) == before + MIB
    # The loader never looks at what stands behind the end of a library.
    with library.open("ab") as file:
        file.write(bytes(3 * MIB))
    assert smallest() == before + 3 * MIB


def container_smallest(command, chart, work):
    """The sentence names the size with room for the run before the one below which nothing starts. A
    byte less than that is refused before a bar is read. The container has no disk."""
    document = plan(command)
    smallest = whole_mib(rooms(document, chart.stat().st_size)[1] + least(document))
    answer, text = failure([*command, CONTAINER, str(smallest - 1)], 1, NO_DISK)
    assert answer == ("setting_rejected", {
        "input": "container_memory_limit", "reason": "value_below_minimum",
        "minimum_bytes": str(smallest)}), (answer, text)
    # Expectation corrected: "needs at least" the smallest container -> the size with room for the run
    # first, because a run in the smallest one can still end for its files.
    # docs/pages/memory-management.md: "The message names the size to order first".
    assert document["closed_trades"] == 6, document
    assert text.startswith(
        f"the container has {in_mib(smallest - 1)}. One {size_to_order(document)}: without one it takes "
        f"{in_mib(document['container_bytes_without_trades'])}, and each adds up to "
        f"{document['container_bytes_per_trade']} bytes. Below {in_mib(smallest)} the run does not start: "
        "program "), text
    assert all(part in text for part in ("bars ", f"room to work {ROOM}", "bar files", "small files",
                                         "beside the program")), text
    assert text.endswith(ending(plan([*command, CONTAINER, str(smallest)], NO_DISK))), text
    assert LIMIT not in text and WORK_LIMIT not in text, text
    # Ordered as the sentence says it, in MiB. Six bars have few orders, so both sizes are enough.
    wanted = measured(command, work)[:2]
    for words in ("One of", "Below"):
        asked = int(re.search(rf"{words} (\d+) MiB", text)[1]) * MIB
        assert measured([*command, CONTAINER, str(asked)], work, NO_DISK)[:2] == wanted, (words, asked)
    # With a word in place of a price the bars can no longer be read.
    chart.write_bytes(chart.read_bytes().replace(b",100,", b",ten,", 1))
    assert failure([*command, CONTAINER, str(smallest)], 1, NO_DISK)[0][0] == "chart_bars_unreadable"
    assert failure([*command, CONTAINER, str(smallest - 1)], 1, NO_DISK)[0] == answer


def container_disk(script, chart, work):
    """On a disk the files of a run take nothing of its container, however many they are. So they have
    no share, and the program has all that is left beside it. In the smallest container a run gives the
    report of one without a limit, also beside a report channel. Only files that are memory count, or
    all of them when nothing tells where they lie."""
    step = {"TEST_TRADE_STEP": "1"}
    long = long_prices(work / "minutes.csv", 20_000, 1)
    many = [*script, "--ohlcv", long, "--input-tf", "1", "--script-tf", "1"]
    asked = [*CHANNEL, "--report-sink-fd", "99"]  # a plan opens nothing

    def beside(document, in_memory=0):
        """What a container keeps for all but the program, with so many bytes of bars in memory."""
        sizes, number = document["formula"], document["total_bytes"]
        return whole_mib(number + sizes["container_fixed_bytes"] - sizes["fixed_bytes"] + in_memory) - number

    usual = plan(many, step)
    smallest = whole_mib(beside(usual) + usual["minimum_bytes"])
    share = plan([*many, CONTAINER, str(usual["container_refused_below_bytes"])],
                 {**step, **NO_DISK})["work_file_limit"]
    plain, limited = (watched([*many, *extra], work, {**FIXED_CLOCK, **step})
                      for extra in ([], [CONTAINER, str(smallest)]))
    assert (limited[0], limited[1]) == (plain[0], 0), limited[0][:2000]
    assert closed_trades(plain[0]) == 20_000 - 2, plain[0][:2000]
    assert limited[3] > share + MIB, f"NOT COMPARED: {limited[3]} bytes in files, a share of {share} without a disk"

    channel = plan([*many, *asked], step)
    size = whole_mib(beside(channel) + channel["minimum_bytes"])
    plain, limited = (beside_a_channel([*many, *extra], work, step) for extra in ([], [CONTAINER, str(size)]))
    assert limited[:2] == plain[:2] and limited[2]["failure"] is None and limited[1], limited[0][:2000]
    assert plan([*many, *asked, "--spill-dir", work, CONTAINER, str(size)],
                {**step, "TMPDIR": str(work)})["report_channel_limit"] is None

    spilled = [*many, "--spill-dir", work]
    for size in (smallest, usual["container_disk_bytes"], 2 * usual["container_disk_bytes"]):
        document = plan([*spilled, CONTAINER, str(size)], step)
        assert (document["work_file_limit"], document["process_memory_limit"]) == \
            (None, size - beside(usual)), (size, document, usual)
        assert all(document[key] == usual[key] for key in usual if key != "stores"), (document, usual)
    answer, text = failure([*spilled, CONTAINER, str(smallest - 1)], 1, step)
    assert answer == ("setting_rejected", {
        "input": "container_memory_limit", "reason": "value_below_minimum",
        "minimum_bytes": str(smallest)}), (answer, text)
    held = "all that is counted of this run" if usual["open"] else "this run whatever its orders do"
    assert text.startswith(f"the container has {in_mib(smallest - 1)}. One of {in_mib(usual['container_disk_bytes'])} "
                           f"has room for {held}. Below {in_mib(smallest)} the run does not start: program "), text

    size = usual["container_bytes"]
    with tempfile.TemporaryDirectory(dir="/dev/shm") as memory:
        # Bars in memory take their size from the program, whether their pages tell it or they are few.
        for source in (long, chart):
            rows = Path(memory, source.name)
            rows.write_bytes(source.read_bytes())
            document = plan([*script, "--ohlcv", rows, "--spill-dir", work, CONTAINER, str(size)])
            assert (document["work_file_limit"], document["process_memory_limit"]) == \
                (None, size - beside(document, rows.stat().st_size)), (source, document)
        # One file of the run in memory, and all of them count.
        document = plan([*spilled, "--report-sink", Path(memory, "rows"), CONTAINER, str(size)], step)
        assert document["work_file_limit"] and document["process_memory_limit"] < size - beside(usual), document

    # No file may grow to 1 MiB here, so its pages can't tell. Then the word of the caller counts.
    few = ["/bin/sh", "-c", 'ulimit -f 1000 && exec "$0" "$@"', *script, "--ohlcv", chart, "--input-tf", "5",
           "--script-tf", "5", "--spill-dir", work]
    env = {key: value for key, value in os.environ.items() if not key.startswith(("PINEFORGE_", "PF_"))}
    wanted = launch(few, 0, extra=FIXED_CLOCK)
    for told, extra in (([], {}), ([PLACE, "disk"], {}), ([], {PLACE_VARIABLE: "disk"})):
        given = [*few, *told, CONTAINER, str(size)]
        unknown = not (told or extra)
        assert bool(plan(given, extra)["work_file_limit"]) == unknown, (told, extra)
        ended = subprocess.run(given, capture_output=True, env={**env, **FIXED_CLOCK, **extra})
        assert (ended.returncode, ended.stdout) == (0, wanted), ended
        assert (b"nothing tells whether files in" in ended.stderr) == unknown, ended.stderr
        assert (f"{PLACE} disk, or {PLACE_VARIABLE}=disk".encode() in ended.stderr) == unknown, ended.stderr


def container_found(command, chart, missing, work):
    """In a container that the system has limited a run without a limit holds itself inside, like one with
    the option, and its stores keep their usual sizes. Where its memory can't go to files nothing holds
    it, and its stores get the sizes that the option would give them. They keep the usual ones where
    these fit whatever the script does, and where a run can't count its memory. Nobody sees more of all
    this. Sizes that the caller sets stay, and of two limits the smaller one holds."""
    group, held = work / "group", []
    group.mkdir()
    env = {key: value for key, value in os.environ.items() if not key.startswith(("PINEFORGE_", "PF_"))}
    env |= {**FIXED_CLOCK, "PF_BATCH_DIAGNOSTIC_FD": "2", "PF_BATCH_TEST_GROUP": str(group)}

    def stores(limit, *options, start=command, **settings):
        """What such a run gives its stores, its lines on the error output, and whether it has counted.
        `held` gets the limit that it holds itself to."""
        (group / "memory.max").write_text(f"{limit}\n", encoding="utf-8")
        ended = subprocess.run([*start, *options], capture_output=True, env={**env, **settings})
        assert ended.returncode == 0, ended
        assert ended.stdout == usual, (limit, options, settings, ended.stdout[:2000])
        lines = ended.stderr.decode().splitlines()
        held[:] = [int(line.split()[1]) for line in lines if line.startswith("held ")]
        return ([int(line.split()[1]) for line in lines if line.startswith("stores ")],
                [line for line in lines if line.startswith("pineforge-run: ")],
                any(line.startswith("start bytes ") for line in lines))

    usual = launch(command, 0, extra=FIXED_CLOCK)
    document = plan(command)
    size, record = document["container_disk_bytes"], work / "run.memory"
    room, off = 2 * (GIB + chart.stat().st_size), {"PINEFORGE_HEAP_FILES": "off"}
    for limit in (size - 32 * MIB, size, size + 32 * MIB, room - 1):
        wanted = plan([*command, CONTAINER, str(limit)])
        for options in ((), (WORK_LIMIT, "auto"), (RECORD, record)):
            # A record has the number of the run, so that one is counted.
            assert stores(limit, *options) == ([], [], RECORD in options), (limit, options)
            # A plan raises what lies beside the program to whole MiB.
            assert len(held) == 1 and 0 <= held[0] - wanted["process_memory_limit"] < MIB, (held, wanted)
        assert recorded(record)["limit_bytes"] == held[0]
        for options in ((), (WORK_LIMIT, "auto"), (RECORD, record)):
            assert stores(limit, *options, **off) == ([wanted["stores"]], [], True), (limit, options, wanted)
            assert not held
    # Without a disk the files have their share, and the line about them stands there as before.
    found, lines, _ = stores(size, **NO_DISK)
    assert found == [plan([*command, CONTAINER, str(size)], NO_DISK)["stores"]] and len(lines) == 1, (found, lines)
    assert not held
    # No container is too small.
    assert stores(MIB) == ([], [], False) and held
    assert stores(MIB, **off)[:2] == ([document["engine_parts"]["smallest_stores"]], []) and not held
    # The library counts with its whole file, which is large in a debug build.
    kept = 64 * MIB + Path(command[2]).stat().st_size
    assert stores(room) == ([], [], False) and room - kept < held[0] < room, (held, room, kept)
    assert stores(room, **off) == ([], [], False) and not held
    # More than any machine has, and no limit.
    for limit in (1 << 60, "max"):
        assert stores(limit, **off) == ([], [], False), limit
        assert stores(limit) == ([], [], False) and not held, limit
    for options, settings, smaller in (
            ([LIMIT, "auto"], {}, False), ([], {VARIABLE: "auto"}, False), ([LIMIT, str(GIB)], {}, True),
            ([CONTAINER, str(size)], {}, False), ([], {CONTAINER_VARIABLE: str(size)}, False),
            ([CONTAINER, str(GIB)], {}, True), ([FLAG, str(SMALLEST)], {}, True)):
        given = [] if FLAG in options else [plan([*command, *options], settings)["stores"]]
        assert stores(size, *options, **settings)[:2] == (given, []), (options, settings, given)
        assert bool(held) == smaller, (options, settings, held)
        assert stores(size, *options, **settings, **off)[:2] == (given, []) and not held, (options, settings, held)
    older = [command[0], "--so", missing, *command[3:]]
    usual = launch(older, 0, extra=FIXED_CLOCK)
    assert stores(size, start=older) == ([], [], False) and held
    assert stores(size, start=older, **off)[:2] == ([], []) and not held
    # A run that nobody can count is held too.
    del env["PF_BATCH_CLOCK"]
    ended = subprocess.run([*command, "--trade-text", work / "names.txt"], capture_output=True, env=env)
    assert ended.returncode == 0 and b"held " in ended.stderr and b"start bytes " not in ended.stderr, ended


def container_binary(runner, script, work):
    """The system counts a mapped bar file as the program's own memory, although it can take the pages back.
    The limit that a run finds by itself leaves room for all of them, also when they are larger than the
    container: a chart, and the feeds of ten symbols with their close times."""
    group, record = work / "group", work / "run.memory"
    group.mkdir()
    (group / "memory.max").write_text(f"{32 * MIB}\n", encoding="utf-8")
    long, short = bars(work / "long.csv", 700_000, 1), bars(work / "short.csv", 60_000, 1)
    frames = ["--input-tf", "1", "--script-tf", "1", "--spill-dir", work]
    chart = ["--ohlcv-bin", binary(runner, long, "TEST:CHART", "--chart")]
    ten = ["--ohlcv", short, *feeds(work, others([binary(runner, short, "TEST:S").name] * 10))]
    for files, settings in ((chart, {}), (ten, {"TEST_OTHER_SYMBOLS": "10"})):
        command, settings = [*script, *files, *frames], {**FIXED_CLOCK, "TEST_TRADE_STEP": "1000", **settings}
        alone = launch(command, 0, extra=settings)
        inside = launch([*command, RECORD, record], 0, extra={**settings, "PF_BATCH_TEST_GROUP": str(group)})
        line = recorded(record)
        print(f"{files[0]}: {line}", flush=True)
        assert inside == alone and closed_trades(alone), inside[:2000]
        assert line["limit_bytes"], f"NOT COMPARED: nothing held this run: {line}"


def container_moves(script, work):
    """A script keeps more than the container has that its run has found by itself. The report is the one
    without a limit, because what has no room goes to files. So it is beside a limit of the user that is
    larger than the container, and beside one for the stores alone. Where nothing can go, because a
    second thread has come or the user doesn't want it, the run goes on as without the container."""
    command = [*script, "--ohlcv", bars(work / "minutes.csv", 400, 1), "--input-tf", "1", "--script-tf", "1",
               "--spill-dir", work]
    document, group, record = plan(command), work / "group", work / "run.memory"
    size, own = document["container_disk_bytes"], all_in_memory(document) + 16 * MIB
    group.mkdir()
    keeps = {"TEST_KEEP_MEMORY": "200", "PF_BATCH_TEST_GROUP": str(group)}
    (group / "memory.max").write_text("max\n", encoding="utf-8")
    alone, code, _ = measured(command, work, keeps)
    assert code == 0 and closed_trades(alone), alone[:2000]
    thread, off = {"TEST_SECOND_THREAD": "1"}, {"PINEFORGE_HEAP_FILES": "off"}
    for limit, options, settings, moves in (
            (size, [], {}, True), (MIB, [], {}, True), (size, [], thread, False), (size, [], off, False),
            (size, [FLAG, str(64 * MIB)], {}, True), (size, [LIMIT, str(GIB)], {}, True),
            (size, [CONTAINER, str(GIB)], {}, True), (size, [LIMIT, str(GIB)], thread, False),
            (GIB, [LIMIT, str(own)], {}, True)):
        (group / "memory.max").write_text(f"{limit}\n", encoding="utf-8")
        output, code, _ = measured([*command, *options, RECORD, record], work, {**keeps, **settings})
        line = recorded(record)
        print(f"container of {limit} bytes, {options} {settings}: exit {code}, {line}", flush=True)
        assert code == 0 and output == alone, output[:2000]
        assert (line.get("moved_bytes", 0) > 100 * MIB) == moves, line
        # The record names the limit that holds, the smaller one.
        assert not moves or (line["limit_bytes"] == own if limit == GIB else line["limit_bytes"] < size), line
    # Without that memory the whole run has room, also in the smallest one. So nothing goes to files, neither
    # while it works nor behind it.
    (group / "memory.max").write_text(f"{MIB}\n", encoding="utf-8")
    output, code, _ = measured([*command, RECORD, record], work, {"PF_BATCH_TEST_GROUP": str(group)})
    line = recorded(record)
    print(f"a script that keeps nothing: exit {code}, {line}", flush=True)
    assert code == 0 and output == alone, output[:2000]
    assert line["limit_bytes"] and "moves" not in line, line


def container_written(script, work):
    """In a container with little room the files that the program makes itself go to the disk while it
    writes them: the lists for its report, and a report that goes into a file. The library has a count of
    its own for what it writes."""
    group, report = work / "group", work / "report.json"
    command = [*script, "--ohlcv", bars(work / "minutes.csv", 40_000, 1), "--input-tf", "1", "--script-tf", "1",
               "--spill-dir", work]
    group.mkdir()
    # The programs leave 32 MiB, so the files go after each 2 MiB.
    (group / "memory.max").write_text(f"{100 * MIB}\n", encoding="utf-8")
    (group / "memory.stat").write_text(f"anon {68 * MIB}\n", encoding="utf-8")
    env = {key: value for key, value in os.environ.items() if not key.startswith(("PINEFORGE_", "PF_"))}
    env |= {"TEST_TRADE_STEP": "1", "PF_BATCH_TEST_GROUP": str(group), "PF_BATCH_DIAGNOSTIC_FD": "2"}
    with report.open("wb") as output:
        ended = subprocess.run(command, stdout=output, stderr=subprocess.PIPE, env=env)
    size, lines = report.stat().st_size, ended.stderr.decode().splitlines()
    sent = [line for line in lines if line.startswith("to the disk ")]
    print(f"a report of {size} bytes: {len(sent)} times a file went to the disk", flush=True)
    assert ended.returncode == 0, ended
    assert size > 8 * MIB, f"NOT COMPARED: a report of {size} bytes"
    for file in ("/pineforge-batch-", "/report.json"):
        assert any(file in line for line in sent), (file, sent)


def container_bars(script, work):
    """The bars alone are more than a small container leaves to the program. Nobody has asked for that limit,
    so the run goes on, and the report is the same: their one array takes its pages from a file. Bars that
    just fit leave 1 MiB to the C code behind them, which would end the run without it."""
    rows, group, record = 280_000, work / "group", work / "run.memory"
    group.mkdir()
    command = [*script, "--ohlcv", bars(work / "minutes.csv", rows, 1), "--input-tf", "1", "--script-tf", "1",
               "--spill-dir", work]
    settings = {"TEST_TRADE_STEP": "1000", "PF_BATCH_TEST_GROUP": str(group)}
    (group / "memory.max").write_text("max\n", encoding="utf-8")
    alone, code, _ = measured(command, work, settings)
    assert code == 0 and closed_trades(alone), alone[:2000]
    # In a container that is far too small the program keeps what it has, and 12 MiB for all else.
    (group / "memory.max").write_text(f"{MIB}\n", encoding="utf-8")
    output, code, _ = measured([*command, RECORD, record], work, settings)
    line = recorded(record)
    print(f"{rows * BAR} bytes of bars: exit {code}, {line}", flush=True)
    assert code == 0 and output == alone, output[:2000]
    assert line["moved_bytes"] > rows * BAR > 12 * MIB, line
    # This run only loads its bars, and then asks malloc itself. Nothing is counted in front of them, and it
    # reads no clock, so it must not get a fixed one.
    rows = 250_000
    assert 0 < 12 * MIB - rows * BAR < MIB
    command = [*script, "--ohlcv", bars(work / "few.csv", rows, 1), "--input-tf", "1", "--script-tf", "1",
               "--spill-dir", work, FLAG, str(64 * MIB)]
    env = {key: value for key, value in os.environ.items() if not key.startswith(("PINEFORGE_", "PF_"))}
    ended = subprocess.run(command, capture_output=True, env={**env, **settings, "PF_BATCH_TEST_LOAD": "1"})
    assert ended.returncode == 0, ended


# The most that a container used, and how often its system has ended a program for its memory.
TELL_THE_CONTAINER = '"$@"; code=$?; cd /sys/fs/cgroup; ' \
    'echo "peak $(cat memory.peak), $(grep -w oom_kill memory.events)" >&2; exit $code'


def container_margin(script, work):
    """By hand, with docker and PINEFORGE_PROCESS_MEMORY_IMAGE, in which the program and the library
    load. Beside the program a container keeps 12 MiB, and the pages of all files on its disk have to
    live there when the program is at its limit. The strategy holds more memory from run to run until
    that limit ends it, while more than the container has goes through the files. There is no swap. A
    run may take its time, but the system of the container never ends it."""
    runner, module = Path(script[0]).resolve(), Path(script[2]).resolve()
    step = {"TEST_TRADE_STEP": "1"}
    chart = long_prices(work / "minutes.csv", 50_000, 1)
    command = [runner, "--so", module, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1", "--spill-dir", work]
    usual, wanted = plan(command, step), launch(command, 0, extra={**FIXED_CLOCK, **step})
    beside = usual["container_disk_bytes"] - usual["total_bytes"]
    wrong = []
    for size in (whole_mib(beside + usual["minimum_bytes"]), usual["container_disk_bytes"], 512 * MIB):
        codes = []
        for held in range(size - beside - 64 * MIB, size - beside, 4 * MIB):
            settings = {**FIXED_CLOCK, **step, "TEST_HOLD_MEMORY": held}
            start = time.monotonic()
            ended = subprocess.run([
                "docker", "run", "--rm", "--network=none", f"--memory={size}", f"--memory-swap={size}",
                *(f"--volume={folder}:{folder}" for folder in {runner.parent, module.parent, work.resolve()}),
                *(f"--env={name}={value}" for name, value in settings.items()),
                os.environ["PINEFORGE_PROCESS_MEMORY_IMAGE"], "sh", "-c", TELL_THE_CONTAINER, "sh", *command,
                CONTAINER, "auto"], capture_output=True)
            codes.append(ended.returncode)
            print(f"container of {in_mib(size)}, limit {size - beside}, held {held}: exit {codes[-1]}, "
                  f"{time.monotonic() - start:.1f} s, {ended.stderr[-300:]!r}", flush=True)
            if codes[-1] == 0:
                wrong += [(size, held, "another report")] * (ended.stdout != wanted)
                continue
            told = json.loads(ended.stdout) if codes[-1] == 1 else {}
            if told.get("code") != "out_of_memory":
                wrong.append((size, held, codes[-1], ended.stdout[-500:]))
            break
        assert codes[0] == 0, f"NOT COMPARED: the first run in {in_mib(size)} ended with {codes[0]}"
    assert not wrong, wrong


def container_full(script, chart, work):
    """The files of a run, its report among them, never take more than their share and the last MiB
    before the sum is taken again. The sentence names both sizes and the one that holds the run. The
    container has no disk."""
    record, step = work / "run.memory", {**NO_DISK, "TEST_TRADE_STEP": "1"}

    def refused(command, size, settings, kept=0):
        document = plan([*command, CONTAINER, str(size)], settings)
        share = document["work_file_limit"]
        text, code, _, most = watched([*command, CONTAINER, str(size), RECORD, record], work, settings,
                                      share if kept is None else kept)
        told = json.loads(text)
        assert (code, told["code"]) == (1, "run_resource_quota_exceeded"), told
        assert (told["args"]["resource"], int(told["args"]["limit"])) == ("scratch_bytes", share), told
        # Expectation corrected: the sentence ended with "a larger container" -> it names the size of
        # one that holds the run. docs/pages/memory-management.md: "When it is smaller than
        # `container_bytes`, the message names that size too".
        assert size < document["container_bytes"] and told["error"].endswith(
            f"their share of a container of {in_mib(size)} is {in_mib(share)}: give the run a larger container; "
            f"one {size_to_order(document)}"), told
        assert LIMIT not in told["error"] and WORK_LIMIT not in told["error"], told
        assert recorded(record)["code"] == told["code"]
        print(f"share {share}, most {most}, {told['args']}, {recorded(record)}", flush=True)
        return told["args"], share, most

    long = long_prices(work / "minutes.csv", 20_000, 1)
    many = [*script, "--ohlcv", long, "--input-tf", "1", "--script-tf", "1"]
    usual = plan(many, step)
    # The size with room for a trade on every bar has room for this run, and it needs that room.
    text, code, _, needed = watched([*many, CONTAINER, str(usual["container_bytes"])], work, step)
    assert code == 0 and closed_trades(text) == 20_000 - 2, text[:2000]
    _, share, most = refused(many, rooms(usual, long.stat().st_size)[0], step)
    assert needed > share + MIB, f"NOT COMPARED: {needed} bytes in files, a share of {share}"
    assert most <= share + MIB, (most, share)

    # The same container, found by the run itself beside a limit for the program alone, holds both too. A number
    # above the program's share changes nothing, and a smaller one leaves more to the files.
    size = rooms(usual, long.stat().st_size)[0]
    usual_limit = plan([*many, CONTAINER, str(size)], step)["process_memory_limit"]
    (work / "memory.max").write_text(f"{size}\n", encoding="utf-8")
    for limit, more in (("auto", 0), (GIB, 0), (usual_limit - 2 * MIB, 2 * MIB)):
        text, code, _, _ = watched([*many, LIMIT, str(limit)], work, {**step, "PF_BATCH_TEST_GROUP": str(work)})
        told = json.loads(text)
        assert (code, told["code"], int(told["args"]["limit"])) == (
            1, "run_resource_quota_exceeded", share + more), (limit, told)
        assert f"their share of a container of {in_mib(size)} is {in_mib(share + more)}: give the run a larger " \
               "container" in told["error"], told

    # The file of the report is full, so everything fits but the report. None of its bytes goes out.
    few = [*script, "--ohlcv", chart, "--input-tf", "5", "--script-tf", "5"]
    size = rooms(plan(few), chart.stat().st_size)[0]
    args, share, most = refused(few, size, NO_DISK, None)
    assert (args["artifact"], args["stage"]) == ("stdout", "publication"), args
    assert most <= share + MIB, (most, share)
    text, code, _, _ = watched([*few, CONTAINER, str(size)], work, NO_DISK, share - MIB)
    assert code == 0 and closed_trades(text), text[:2000]


def container_channel(script, chart, work):
    """The same beside a report channel. The program that watches the run has its files in that
    container too: a copy of the report, which it hands on when it is whole."""
    step = {**NO_DISK, "TEST_TRADE_STEP": "1"}
    asked = [*CHANNEL, "--report-sink-fd", "99"]  # a plan opens nothing
    long = long_prices(work / "minutes.csv", 20_000, 1)
    many = [*script, "--ohlcv", long, "--input-tf", "1", "--script-tf", "1"]
    usual = plan([*many, *asked], step)
    text, rows, told, needed = beside_a_channel(
        [*many, CONTAINER, str(usual["container_bytes"])], work, step)
    assert told["failure"] is None and rows and closed_trades(text) == 20_000 - 2, (told, text[:2000])

    size = rooms(usual, long.stat().st_size)[0]
    document = plan([*many, *asked, CONTAINER, str(size)], step)
    shares = document["work_file_limit"] + document["report_channel_limit"]
    text, rows, told, most = beside_a_channel([*many, CONTAINER, str(size)], work, step)
    failed = json.loads(text)
    # Either program can be the first to need more than its share. No row goes out then.
    assert (failed["code"], rows) == ("run_resource_quota_exceeded", b"") and told["failure"], (failed, told)
    assert in_mib(size) in failed["error"], failed
    # Expectation corrected: both ended with "a larger container" -> the run names the size of one that
    # holds it, and the other program says who names it. docs/pages/memory-management.md: "When it is
    # smaller than `container_bytes`, the message names that size too", or it "asks for the plan".
    asks = ": give the run a larger container; "
    assert failed["error"].endswith((f"{asks}one {size_to_order(document)}", asks + ASK_THE_PLAN)), failed
    assert needed > shares + MIB, f"NOT COMPARED: {needed} bytes in files, shares of {shares}"
    assert most <= shares + MIB, (most, shares)

    few = [*script, "--ohlcv", chart, "--input-tf", "5", "--script-tf", "5"]
    size = rooms(plan([*few, *asked]), chart.stat().st_size)[0]
    limited, plain = (beside_a_channel([*few, *extra], work, NO_DISK)[:3] for extra in ([CONTAINER, str(size)], []))
    assert limited[:2] == plain[:2] and closed_trades(plain[0]), (limited, plain)
    assert limited[2]["failure"] is None, limited


def container_auto(command, work):
    """`auto` is the limit that the system has set: in the newer file, or else in the older one."""
    size = plan(command)["container_bytes"]
    group = work / "group"
    newer, older = group / "memory.max", group / "memory" / "memory.limit_in_bytes"
    older.parent.mkdir(parents=True)
    settings = {"PF_BATCH_DIAGNOSTIC_FD": "2", "PF_BATCH_TEST_GROUP": str(group)}
    automatic = [*command, CONTAINER, "auto"]

    def without_a_limit():
        document = plan(automatic, settings)
        assert [document[key] for key in ("container_memory_limit", "work_file_limit", "process_memory_limit")] \
            == [None] * 3, document
        answer, text = failure(automatic, 2, settings)
        assert answer == USAGE and "write its memory in bytes" in text, (answer, text)

    without_a_limit()
    older.write_text(f"{size}\n", encoding="utf-8")
    wanted = plan([*command, CONTAINER, str(size)])
    assert plan(automatic, settings) == wanted
    assert plan(command, {**settings, CONTAINER_VARIABLE: "auto"}) == wanted
    # So the older file writes that there is no limit: the most whole pages that its number can hold.
    page = os.sysconf("SC_PAGE_SIZE")
    older.write_text(f"{((1 << 63) - 1) // page * page}\n", encoding="utf-8")
    without_a_limit()
    newer.write_text(f"{size}\n", encoding="utf-8")
    assert plan(automatic, settings) == wanted
    # A limit that is too small is refused like a number.
    newer.write_text("1048576\n", encoding="utf-8")
    assert failure(automatic, 1, settings) == failure([*command, CONTAINER, str(MIB)], 1)
    older.write_text(f"{size}\n", encoding="utf-8")
    for text in ("max\n", "512M\n", "-1\n", ""):
        newer.write_text(text, encoding="utf-8")
        without_a_limit()


def container_options(command, unspilled, unknown):
    """The option stands alone. The flag wins over its variable, and a plan is never refused."""
    size = plan(command)["container_bytes"]
    wanted = plan([*command, CONTAINER, str(size)])
    assert plan([*command, CONTAINER, str(size)], {CONTAINER_VARIABLE: "64M"}) == wanted
    assert plan(command, {CONTAINER_VARIABLE: str(size)}) == wanted
    for extra, settings in (([LIMIT, "auto"], {}), ([LIMIT, str(GIB)], {}), ([], {VARIABLE: "auto"}),
                            ([WORK_LIMIT, "auto"], {}), ([WORK_LIMIT, str(GIB)], {}), ([], {WORK_VARIABLE: str(GIB)}),
                            (["--bench"], {}), (["--report-replay"], {}), (["--metrics-only=auto"], {}),
                            ([], {"PF_SCRATCH_ARENA_FD": "5"}), ([], {"PF_RUN_QUOTA_MODE": "managed"})):
        for asked, variable in (([CONTAINER, str(size)], {}), ([], {CONTAINER_VARIABLE: str(size)})):
            answer, text = failure([*unspilled, *asked, *extra], 2, {**settings, **variable})
            assert answer == USAGE and CONTAINER in text, (extra, settings, asked, text)
    # Too small, with a channel, and for a library that can't count. The container has no disk.
    small = plan([*command, CONTAINER, "1"], NO_DISK)
    assert (small["container_memory_limit"], small["work_file_limit"], small["process_memory_limit"]) == \
        (1, 4 * MIB, 0), small
    channel = plan([*command, *CHANNEL, CONTAINER, str(size + 48 * MIB)], NO_DISK)
    wanted = plan([*command, CONTAINER, str(size)], NO_DISK)
    # Expectation corrected: work_file_limit -> its sum with report_channel_limit, because
    # docs/pages/memory-management.md now gives the channel's copy of the report a part of that share.
    assert (channel["process_memory_limit"], channel["work_file_limit"] + channel["report_channel_limit"]) == \
        (wanted["process_memory_limit"], wanted["work_file_limit"]), channel
    nothing = plan([*unknown, *CHANNEL, CONTAINER, str(size)])
    assert [nothing[key] for key in ("container_memory_limit", "work_file_limit", "report_channel_limit",
                                     "process_memory_limit")] == [size, None, None, None], nothing


def container_no_disk(unspilled, work):
    """Where the files of a run are memory, a limit for the program alone doesn't hold them. The run goes
    on with the same report, and one line says so. A run without a limit gets one about its container
    there when the system has limited it."""
    size, group = 512 * MIB, work / "memory.max"
    env = {key: value for key, value in os.environ.items() if not key.startswith(("PINEFORGE_", "PF_"))}
    env.update(FIXED_CLOCK, TMPDIR="", PF_BATCH_DIAGNOSTIC_FD="2", PF_BATCH_TEST_GROUP=str(work))

    def ended(*options, limit=size, settings=()):
        group.write_text(f"{limit}\n", encoding="utf-8")
        result = subprocess.run([*unspilled, *options], capture_output=True, env={**env, **dict(settings)})
        return (result.returncode, result.stdout), [
            line for line in result.stderr.decode().splitlines() if line.startswith("pineforge-run: ")]

    with tempfile.TemporaryDirectory(dir="/dev/shm") as memory:
        on_disk, in_memory = ["--spill-dir", work], ["--spill-dir", memory]
        usual = ended(*on_disk, limit="max")
        assert usual[0][0] == 0 and usual[1] == [], usual
        assert ended(*on_disk) == usual
        # The engine takes no folder that says itself that it is memory. The line changes nothing there.
        plain = ended(*in_memory, limit="max")
        assert plain[1] == [], plain
        answer, lines = ended(*in_memory)
        assert answer == plain[0] and len(lines) == 1, (answer, lines)
        for part in (f"the container has {in_mib(size)}", "the files of this run count in it",
                     f"{CONTAINER} auto", f"{CONTAINER_VARIABLE}=auto"):
            assert part in lines[0], lines
        # Expectation corrected: no line beside --work-file-limit auto -> the same line as without it, because
        # docs/pages/memory-management.md now says that auto limits nothing.
        assert ended(*in_memory, WORK_LIMIT, "auto")[1] == lines
        # Not beside a setting, nor where the setting can't stand, nor for a plan or a closed run.
        for options in ([*in_memory, WORK_LIMIT, str(GIB)], [*in_memory, LIMIT, "auto", WORK_LIMIT, str(GIB)],
                        [*in_memory, CONTAINER, "auto"], [*in_memory, "--bench"], [*in_memory, PLAN], JAILED):
            (_, output), lines = ended(*options)
            assert lines == [] and CONTAINER.encode() not in output, (options, output, lines)

        # Expectation corrected: a limit for the program is refused here -> the run goes on and says so, because
        # docs/pages/memory-management.md now says what holds these files then: nothing, or a limited container.
        least_size = plan([*unspilled, *IN_MEMORY])["container_refused_below_bytes"]
        for options, settings in (([LIMIT, "auto"], {}), ([LIMIT, str(GIB)], {}), ([], {VARIABLE: "auto"}),
                                  ([LIMIT, "auto", WORK_LIMIT, "auto"], {})):
            for limit in ("max", size, least_size):
                answer, lines = ended(*IN_MEMORY, *options, limit=limit, settings=settings)
                holds = f"they come on top of it; {CONTAINER} in its place" if limit == "max" else \
                    f"its container of {in_mib(limit)}"
                assert (answer, lines) == (usual[0], [
                    f"pineforge-run: {LIMIT} holds the program alone, and with {PLACE} memory the files of this run "
                    f"are memory too, so {holds} holds both"]), (options, limit)
        _, lines = ended(*in_memory, LIMIT, "auto")
        assert len(lines) == 1 and f"in {memory} the files of this run" in lines[0], lines
        # Below that size the container is refused as such, whatever the limit for the program says.
        (code, text), _ = ended(*IN_MEMORY, LIMIT, "auto", limit=least_size - 1)
        assert code == 1 and json.loads(text)["args"]["input"] == "container_memory_limit", text
        assert launch([*unspilled, *on_disk, LIMIT, "auto"], 0, extra=FIXED_CLOCK) == usual[0][1]
        assert plan([*unspilled, *in_memory, LIMIT, "auto"]) == plan([*unspilled, *on_disk, LIMIT, "auto"])


def container_closed(script, chart, work):
    """The plan of a closed run names an area that fits into the container, and a run takes it."""
    script = [*script, *JAILED]
    for rows, channel in ((6, []), (200_000, []), (6, CHANNEL), (200_000, CHANNEL)):
        command = [*script, "--chart-bars", str(rows), *channel]
        usual = plan(command)
        around, least = usual["container_bytes"], usual["formula"]["scratch_area_least_bytes"]
        # A report channel keeps a copy of the report, with half of the small files.
        sizes = usual["formula"]
        copied = sizes["live_report_bytes"] + rows * (
            sizes["chart_bar_report_bytes"] + sizes["closed_trade_report_bytes"])
        room, small = (copied, 2 * MIB) if channel else (0, 0)
        # All that lies in neither the program, its area nor that copy is the same in each container.
        kept = around - usual["total_bytes"] - room
        smallest = whole_mib(kept + plan(command, area(least))["minimum_bytes"])
        assert usual["container_refused_below_bytes"] == smallest, (smallest, usual)
        shares = []
        for size in (smallest, around - MIB, around, around + MIB, 2 * around):
            document = plan([*command, CONTAINER, str(size)])
            shared, limit = document["scratch_area_bytes"], document["process_memory_limit"]
            assert ("report_channel_limit" in document) == bool(channel), document
            copy = document.get("report_channel_limit", 0) - small
            assert "work_file_limit" not in document and document["container_memory_limit"] == size, document
            assert size - limit - copy == kept and limit >= document["minimum_bytes"], (size, document, usual)
            assert shared % MIB == 0 and shared >= least and document["arena"] == shared, document
            assert document["container_bytes"] == around and document["formula"] == usual["formula"], document
            assert plan([*command, CONTAINER, str(size)], area(shared)) == document, size
            shares.append((shared, copy, limit - document["minimum_bytes"]))
        assert shares[2] == (usual["scratch_area_bytes"], room,
                             usual["total_bytes"] - usual["minimum_bytes"]), shares
        assert all(one[0] <= more[0] and one[1] <= more[1] for one, more in zip(shares, shares[1:])), shares
        assert shares[4][0] > shares[2][0] and (shares[4][1] > room or not channel), shares

    bars(chart, 20_000, 5)
    command = [*script, "--ohlcv", chart, "--input-tf", "5", "--script-tf", "5"]
    output, code, _ = measured([*command, CONTAINER, "1"], work, area(least))
    told = json.loads(output)
    assert (code, told["code"], told["args"]["input"]) == (1, "setting_rejected", "container_memory_limit"), told
    usual = plan(command)
    assert int(told["args"]["minimum_bytes"]) == usual["container_refused_below_bytes"], (told, usual)
    # What finds no room in a closed run can't go to a disk, so these runs get room for all that is counted.
    size = whole_mib(usual["container_bytes"] - usual["total_bytes"] + all_in_memory(plan(command, area(least))))
    document = plan([*command, CONTAINER, str(size)])
    assert document["scratch_area_bytes"] == least, document
    limited, usual = (measured([*command, *asked], work, area(least)) for asked in ([CONTAINER, str(size)], []))
    assert limited[1] == usual[1] == 0 and without(limited[0], HIGH_WATER) == without(usual[0], HIGH_WATER), limited
    # An area that is too small, and a report into a file, for which a closed run has no room.
    output, code, _ = measured([*command, CONTAINER, str(size)], work, {"TEST_TRADE_STEP": "1", **area(MIB)})
    # Expectation corrected: the sentence ended with "a larger container" -> it says who names its size.
    # docs/pages/memory-management.md: "it asks for the plan".
    assert code == 1 and json.loads(output)["error"].endswith(
        f"scratch_area_bytes: {least} in a container of {in_mib(size)}: give the run a larger container; "
        + ASK_THE_PLAN), output
    full = work / "full.json"
    full.write_bytes(b" " * 4 * MIB)
    env = {key: value for key, value in os.environ.items() if not key.startswith(("PINEFORGE_", "PF_"))}
    with full.open("ab") as target:
        subprocess.run([sys.executable, "-I", "-S", "-c", STARTER, work / "end", *command, CONTAINER, str(size)],
                       stdout=target, env={**env, **area(least)}, check=True)
    told = json.loads(full.read_bytes()[4 * MIB:])
    assert told["code"] == "run_resource_quota_exceeded" and "into a pipe" in told["error"], told


def memory_used_up(command, work, how):
    """A script that never stops taking memory, where its memory may not go to files."""
    usual, record = plan(command), work / "run.memory"
    for asked in ([LIMIT, str(all_in_memory(usual) + 16 * MIB)], [CONTAINER, str(usual["container_bytes"])]):
        document = plan([*command, *asked])
        limit = document["process_memory_limit"]
        output, code, peak = measured([*command, *asked, RECORD, record], work,
                                      {"TEST_FILL_MEMORY": how, "PINEFORGE_HEAP_FILES": "off"})
        print(f"{how}: limit {limit} peak {peak} distance {limit - peak} exit {code}", flush=True)
        told, line = json.loads(output), recorded(record)
        assert (code, told["code"], told["args"]) == (1, "out_of_memory", {}), told
        assert all(part in told["error"] for part in (str(limit), *PARTS)), told
        assert told["error"].endswith(ending(document)), (told, document)
        if CONTAINER in asked:
            assert f"its share of {in_mib(limit)} in a container of {in_mib(usual['container_bytes'])}" in told["error"], told
        assert (line["limit_bytes"], line["trades"], line["code"]) == (limit, None, "out_of_memory"), line
        if compares_memory(f"highest use {peak} bytes, limit {limit} bytes"):
            assert max(peak, line["peak_bytes"]) <= limit, (peak, line)


def memory_moves(script, work):
    """A script whose lists take many times what the limit leaves gives the same report: they go to files."""
    command = [*script, "--ohlcv", bars(work / "minutes.csv", 400, 1), "--input-tf", "1", "--script-tf", "1",
               "--spill-dir", work]
    record, keeps = work / "run.memory", {"TEST_KEEP_MEMORY": "200"}
    limit = [LIMIT, str(all_in_memory(plan(command)) + 16 * MIB), RECORD, record]
    alone, code, _ = measured(command, work, keeps)
    assert code == 0 and closed_trades(alone), alone[:2000]
    # A limit for the work files that the program works out for itself does not count them.
    for more in ([], [WORK_LIMIT, "auto"]):
        output, code, _ = measured([*command, *limit, *more], work, keeps)
        line = recorded(record)
        print(f"{more}: exit {code}, {line}", flush=True)
        assert code == 0 and output == alone, output[:2000]
        assert line["code"] is None and line["moves"] > 1 and line["moved_bytes"] > 150 * MIB, line
    # The user's own limit holds for them.
    output, code, _ = measured([*command, *limit, WORK_LIMIT, str(64 * MIB)], work, keeps)
    line = recorded(record)
    assert (code, json.loads(output)["code"], line["code"]) == (1, "out_of_memory", "out_of_memory"), output
    assert line["moved_bytes"] <= 64 * MIB, line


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
    contained = {**usual, **FIXED_CLOCK, CONTAINER_VARIABLE: str(document["container_bytes"])}
    assert start(0, settings=contained) == start(0, settings={**usual, **FIXED_CLOCK})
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
        rest += [document[key] for key in document if key.startswith("container_")]
        assert number is None and files > chart.stat().st_size and not any(rest), document
        assert document["open"] is None and document["formula"] is None, document
    elif case == "plan_sums":
        document = plan(command)
        assert document["engine"] is not None, "NOT COMPARED: the engine counted nothing"
        assert all_in_memory(document) == sum(document[part] for part in PARTS) \
            + document["engine_parts"]["smallest_stores"], document
        # Expectation corrected: the smallest limit is that sum -> the program, its bars and 12 MiB,
        # whatever its lists and orders could need, because docs/pages/memory-management.md now says
        # that what finds no room goes to the disk.
        assert document["minimum_bytes"] == least(document) < all_in_memory(document), document
        # A list of 100,000 numbers with twice the room, and its old block while it grows.
        lists = plan(command, {"TEST_LISTS": "1"})
        assert lists["engine_parts"]["lists"] == 3 * 800_000, lists
        assert lists["engine"] - document["engine"] == 3 * 800_000, lists
        # The script does not calculate a bar again, but this setting makes it do so. Then
        # a var list has a copy, and one to undo it.
        again = plan([*command, "--overrides", '{"calc_on_order_fills":"true"}'], {"TEST_LISTS": "1"})
        assert again["engine_parts"]["lists"] == 5 * 800_000, again
        # What the settings let live at one moment has its room in the files.
        few, many = (plan([*command, "--overrides", json.dumps({"max_unfilled_orders": most, "pyramiding": most})])
                     for most in ("1", "10000"))
        assert many["files_bytes"] > few["files_bytes"], (few, many)
        assert totals(many) == by_sum(many["formula"], 6, size=chart.stat().st_size), many
        for other in (lists, again, few, many):
            assert other["minimum_bytes"] == document["minimum_bytes"], (other, document)
        # The rows of closed trades that the script never reads go back while the run goes on, where
        # the report gets them during the run.
        for start, returned in ((command, True), ([*unspilled, *JAILED], False)):
            usual, never = (plan(start, settings) for settings in ({}, {"TEST_NEVER_READS_TRADES": "1"}))
            assert (usual["trade_rows_returned"], never["trade_rows_returned"]) == (False, returned), (usual, never)
            expected = usual["formula"]["closed_trade_work_bytes"] - (216 if returned else 0)
            assert never["formula"] == {**usual["formula"], "closed_trade_work_bytes": expected}, (usual, never)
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
        launch([*script, "--capabilities-json"], 0,
               extra={VARIABLE: "1", WORK_VARIABLE: "auto", CONTAINER_VARIABLE: "auto"})
    elif case == "limit_usage":
        for option, variable in ((LIMIT, VARIABLE), (WORK_LIMIT, WORK_VARIABLE), (CONTAINER, CONTAINER_VARIABLE)):
            for text in ("64M", "-1", str(1 << 64), "+1", " 1", "", "Auto"):
                assert failure([*command, f"{option}={text}"], 2)[0] == USAGE, (option, text)
                assert failure(command, 2, {variable: text})[0] == USAGE, (variable, text)
            assert failure([*command, option], 2)[0] == USAGE, option
    elif case == "limit_missing":
        for asked in ([LIMIT, str(GIB)], [LIMIT, "auto"], [CONTAINER, str(GIB)], record):
            assert failure([*unknown, *asked], 1)[0] == \
                ("strategy_library_incompatible", {"reason": "setter_missing"}), asked
    elif case == "limit_parts":
        limit_parts(command)
    elif case == "limit_minimum":
        below_minimum(command, chart, work)
    elif case == "limit_few_calls":
        few_calls(script, work)
    elif case == "harness_limit_few_calls":  # the same with the Python program
        few_calls([sys.executable, "-B", RUN_JSON, "--so", module], work)
    elif case == "limit_at_once":
        refused_at_once(command, work)
    elif case in ("limit_throws", "limit_noexcept"):
        memory_used_up(command, work, case[len("limit_"):])
    elif case == "limit_moves":
        memory_moves(script, work)
    elif case == "limit_files":
        limit_for_files(command, work)
    elif case == "limit_own_files":
        limit_for_all_files(script, work, 8_000)
    elif case == "container_shares":
        container_shares(script, work)
    elif case == "container_files":
        container_files(script, chart, work)
    elif case == "container_smallest":
        container_smallest(command, chart, work)
    elif case == "container_disk":
        container_disk(script, chart, work)
    elif case == "container_margin":
        container_margin(script, work)
    elif case == "container_found":
        container_found(command, chart, missing, work)
    elif case == "container_binary":
        container_binary(runner, script, work)
    elif case == "container_moves":
        container_moves(script, work)
    elif case == "container_written":
        container_written(script, work)
    elif case == "container_bars":
        container_bars(script, work)
    elif case == "container_full":
        container_full(script, chart, work)
    elif case == "container_channel":
        container_channel(script, chart, work)
    elif case == "container_auto":
        container_auto(command, work)
    elif case == "container_options":
        container_options(command, unspilled, unknown)
    elif case == "container_no_disk":
        container_no_disk(unspilled, work)
    elif case == "container_closed":
        container_closed(script, chart, work)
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
        # Beside a report channel the engine keeps no recorded value in files, but the channel's copy
        # has them all. So in a small container that copy is the first to need more than its share.
        settings = {"PINEFORGE_TEST_DECLARED_SERIES": "30", **NO_DISK}
        recorded_run, asked = [*unspilled, "--outputs"], [*CHANNEL, "--report-sink-fd", "99"]
        long_prices(chart, 10_000, 5)
        size = rooms(plan([*recorded_run, *asked], settings), chart.stat().st_size)[0]
        share = plan([*recorded_run, *asked, CONTAINER, str(size)], settings)["report_channel_limit"]
        text, rows, told, _ = beside_a_channel([*recorded_run, CONTAINER, str(size)], work, settings)
        failed = json.loads(text)
        assert (failed["code"], failed["args"]["limit"], rows) == ("run_resource_quota_exceeded", share, b""), told
        # Expectation corrected: as in the closed run, the sentence says who names the size.
        assert failed["error"] == (
            f"the report channel's copy of the report needs more than {in_mib(share)}, its share of a "
            f"container of {in_mib(size)}: give the run a larger container; {ASK_THE_PLAN}"), failed
    elif case == "record":
        every_end(command, work)
    elif case == "entrypoint":
        started_by_the_image(runner, module, chart, work)
    elif case.startswith("trades_"):
        any_trades(command, chart, work, int(case.split("_")[1]))
    elif case.startswith("orders_"):
        many_orders(script, work, int(case.split("_")[1]))
    elif case.startswith("live_files_"):
        live_files(script, work, int(case.split("_")[2]))
    elif case == "memory_files_refused":
        memory_files_refused(unspilled, work)
    elif case == "harness_memory_files_refused":  # the same with the Python program
        memory_files_refused([sys.executable, "-B", RUN_JSON, *unspilled[1:]], work)
    elif case.startswith("memory_files_channel_"):
        memory_files_channel(script, work, int(case.split("_")[3]))
    elif case.startswith("memory_files_"):
        memory_files(script, work, int(case.split("_")[2]))
    elif case.startswith("harness_memory_files_"):
        memory_files([sys.executable, "-B", RUN_JSON, "--so", module], work, int(case.split("_")[3]))
    elif case == "uncounted_orders":
        uncounted_orders(script, work)
    elif case.startswith("names_"):
        *told, orders, lots, characters = case.split("_")[1:]
        long_names(script, work, bool(told), int(orders), int(lots), int(characters))
    elif case.startswith("many_trades_"):
        many_trades(script, work, int(case.split("_")[2]))
    elif case.startswith("harness_many_trades_"):  # the same with the Python program
        many_trades([sys.executable, "-B", RUN_JSON, "--so", module], work, int(case.split("_")[3]))
    elif case.startswith("made_requests_"):
        made_requests(script, work, int(case.split("_")[2]))
    elif case == "pipes":
        bars_from_pipes(script, work)
    elif case == "pipe_file":
        file_of_a_pipe(script, work, "pineforge-run",
                       "the memory of a run can only be counted for regular bar files: /dev/stdin")
    elif case == "long_lines":
        long_lines(script, work)
    elif case == "harness_pipes":  # these three with the Python program
        bars_from_pipes([sys.executable, "-B", RUN_JSON, "--so", module], work)
    elif case == "harness_pipe_file":
        file_of_a_pipe([sys.executable, "-B", RUN_JSON, "--so", module], work, "run_json",
                       "error: a memory plan needs regular bar files, got /dev/stdin")
    elif case == "harness_long_lines":
        long_lines([sys.executable, "-B", RUN_JSON, "--so", module], work)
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
