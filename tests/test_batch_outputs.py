# SPDX-License-Identifier: Apache-2.0
"""What a run records with --outputs goes from its rows into the report and is never kept.

usage: test_batch_outputs.py CASE pineforge-run-test MODULE MODULE_WITHOUT_SINK [pineforge-run-test ...]

Every further program has to print the same reports as the first one. The case `once` gets the library
that counts allocations there.
"""
import hashlib
import json
import os
from pathlib import Path
import re
import shlex
import sys
import tempfile
import time

from test_batch_memory_limit import FIXED_CLOCK, RUN_JSON, SMALLEST, launch
from test_batch_process_memory import (BAR, GIB, LIMIT, MIB, PARTS, all_in_memory, bars, failure, measured,
                                       plan)

PYTHON = [sys.executable, "-B", RUN_JSON]
COUNTS = (10_000, 100_000, 1_000_000)


def lists(report):
    """The text of the recorded outputs, the last part before the fingerprint."""
    return report[report.index(b',"outputs":{"schema_version":'):report.rindex(b',"fingerprint":{')]


def file_of_the_run(spill):
    """The rows that the engine has written. No name leads to the file, so the descriptors of the program
    are looked through. It has started this one through a shell."""
    process, folder = os.getppid(), f"{spill.resolve()}/pineforge-batch-"
    while True:
        for entry in Path(f"/proc/{process}/fd").iterdir():
            if os.readlink(entry).startswith(folder) and entry.read_bytes().startswith(b'{"schema":"pf-report-sink"'):
                return entry
        process = int(Path(f"/proc/{process}/stat").read_text().rpartition(")")[2].split()[1])


def change(what, spill):
    """Changes the finished file of a run before the program reads it."""
    path = file_of_the_run(spill)
    lines = path.read_bytes().splitlines(keepends=True)
    tag = b'["V",' if what == "event" else b'["O",'
    at = next(index for index, line in enumerate(lines) if line.startswith(tag))
    if what == "event":
        # One event less, in a file that is right in itself.
        del lines[at]
        at = -1
        text = json.loads(lines[at])
        text["counts"]["V"] -= 1
        text["sha256"] = hashlib.sha256(b"".join(lines[:at])).hexdigest()
    else:
        text = json.loads(lines[at])
        text[1 if what == "row" else 4] += 1  # the number of the row, or its first value
    lines[at] = json.dumps(text, separators=(",", ":")).encode() + b"\n"
    path.write_bytes(b"".join(lines))


def flat_memory(command, chart, work):
    """A long run takes what a short one takes, but for its bars."""
    # The system keeps the size of a process apart for each processor.
    os.sched_setaffinity(0, {min(os.sched_getaffinity(0))})
    first = None
    for count in COUNTS:
        bars(chart, count, 5)
        begin = time.monotonic()
        output, code, peak = measured([*command, "--memory-limit", str(SMALLEST)], work)
        seconds, rest = time.monotonic() - begin, peak - count * BAR
        print(f"{count} bars: exit {code} in {seconds:.1f} s, peak {peak}, without the bars {rest}", flush=True)
        assert code == 0 and b'"bar_index":%d,' % (count - 1) in output, f"NOT COMPARED: {output[:500]!r}"
        first = first or rest
        # Expectation corrected: at most 1 MiB less -> at most 4 MiB less, because beside other programs
        # the short run's own peak can lie higher. Less by 8 bytes a bar would still be seen: then the
        # bars take less than is counted here, and a run that grows could hide behind them.
        assert -4 * MIB <= rest - first <= MIB, f"{count} bars: {rest - first} bytes more than with {COUNTS[0]}"


def one_number(command, chart, work):
    """The number grows with the bars only, and it is enough."""
    first = None
    for count in COUNTS:
        bars(chart, count, 5)
        document = plan(command)
        number = all_in_memory(document)
        print(f"{count} bars: number {number}", flush=True)
        fixed = {part: document[part] for part in PARTS if part not in ("bars", "spare")}
        first = first or fixed
        assert document["bars"] == count * BAR and fixed == first, (document, first)
        output, code, peak = measured([*command, LIMIT, str(number)], work)
        print(f"{count} bars: exit {code}, peak {peak}, peak / number {peak / number:.3f}", flush=True)
        assert code == 0 and peak <= number, output[:500]


def same_bytes(runners, module, without_sink, options, chart):
    """The Python program writes the same text, and so does a library that keeps the rows itself."""
    bars(chart, 4_100, 5)
    for rows, series in ((0, 10), (1, 10), (4_095, 10), (4_096, 10), (4_097, 10), (4, 0)):
        def run(program, library):
            return launch([*program, "--so", library, *options], 0, extra={
                "TEST_ROWS": str(rows), "TEST_SERIES": str(series), **FIXED_CLOCK})

        report = run(runners[:1], module)
        print(f"{rows} rows, {series} series: {len(report)} bytes {hashlib.sha256(report).hexdigest()}", flush=True)
        recorded = json.loads(report)["outputs"]
        last = recorded["events"][-1]["bar_index"] if rows else -1
        assert len(recorded["bars"]["open_ms"]) == rows == last + 1, "NOT COMPARED: other rows were recorded"
        assert [one["slot"] for one in recorded["series"]] == list(range(series)), recorded["series"]
        assert lists(report) == lists(run(PYTHON, module)), "not the text of the Python program"
        assert lists(report) == lists(run(runners[:1], without_sink)), "not the text without a file"
        for other in runners[1:]:
            assert report == run([other], module), f"not the report of {other}"


def refused(command, spill):
    """One line in place of the report, in the words that were always used."""
    cases = [({"TEST_WRONG": "slot"}, "invalid output slot"), ({"TEST_WRONG": "event"}, "missing event output")]
    for what, words in (("row", "output row mismatch"), ("event", "report sink receipt mismatch"),
                        ("value", r"primary sink line \d+ bytes=\d+: trailer or digest mismatch")):
        cases.append(({"TEST_AFTER_RUN": shlex.join([sys.executable, "-B", __file__, "change", what, str(spill)])},
                      words))
    for settings, words in cases:
        output = launch(command, 1, extra=settings)
        document = json.loads(output)
        said = document.pop("error")
        assert output.count(b"\n") == 1 and re.fullmatch(words, said), (settings, output)
        assert document == {"engine": "pineforge", "code": "harness_internal_error", "args": {}}, output


def nothing_stays(command, spill):
    """Whatever ends a run, its files are gone. While it goes on none of them has a name, so the engine
    doesn't wait until its rows have reached the disk, and nothing is left behind by a run that is killed."""
    names = spill.parent / "names"
    look = shlex.join(["sh", "-c", f"ls -A {shlex.quote(str(spill))} > {shlex.quote(str(names))}"])
    json.loads(launch(command, 0, extra={"TEST_AFTER_RUN": look}))
    assert names.read_bytes() == b"", f"files with a name before the report is made: {names.read_bytes()!r}"
    limit = [LIMIT, str(all_in_memory(plan(command)))]
    taken = {"TEST_TAKE_MEMORY": "1", "PINEFORGE_HEAP_FILES": "off"}  # with files for it no memory ever ends
    for end, status, more, settings in (("a report", 0, [], {}), ("a refusal", 1, [], {"TEST_WRONG": "slot"}),
                                        ("no memory", 1, limit, taken)):
        document = json.loads(launch([*command, *more], status, extra=settings))
        print(f"{end}: {document.get('code')} {document.get('error')}", flush=True)
        assert ("error" in document) == bool(status), document
        assert not list(spill.iterdir()), (end, list(spill.iterdir()))


def open_files(command, options, module, work):
    """A run may have more lists than files that a process opens by default. Without lists it opens none."""
    shape = {"TEST_SERIES": "100", **FIXED_CLOCK}

    def few(which, *more):
        return launch(["sh", "-c", f'ulimit {which} 64 && exec "$@"', "sh", *command, *more], 0, extra=shape)

    assert few("-S -n") == launch(command, 0, extra=shape)
    named = few("-n", "--report-sink", work / "native.sink")
    assert not {"bars", "series", "events"} & set(json.loads(named)["outputs"]), named
    assert lists(named) == lists(launch([*PYTHON, "--so", module, *options, "--report-sink", work / "python.sink"],
                                        0, extra=shape))


def taken_as_text(command, counter, chart, work):
    """The rows of the bars go into the report as they stand. To take one apart needs memory several times."""
    count, path, asked = 20_000, work / "allocations", []
    bars(chart, count, 5)
    for words in (command, [word for word in command if word != "--outputs"]):
        path.write_bytes(bytes(8))
        report = json.loads(launch(words, 0, extra={
            "TEST_EVENT_EVERY": str(count), "LD_PRELOAD": str(counter), "ALLOCATION_COUNT": str(path)}))
        assert report["summary"]["bars_processed"] == count, "NOT COMPARED: another number of bars"
        assert ("outputs" in report) == (words is command), "NOT COMPARED: the wrong run has outputs"
        asked.append(int.from_bytes(path.read_bytes(), sys.byteorder))
    recorded, without = asked
    print(f"{count} bars: {recorded} allocations with recorded outputs, {without} without", flush=True)
    assert without, "NOT COMPARED: nothing was counted"
    assert recorded - without < count, f"rows are taken apart: {(recorded - without) / count:.1f} allocations a bar"


def refused_by_name(command):
    """The rows that a library keeps itself have no upper number."""
    answer, text = failure([*command, LIMIT, str(GIB)], 1)
    assert answer == ("strategy_library_incompatible", {"reason": "setter_missing"}), (answer, text)
    assert "strategy_set_report_sink_v1" in text, text
    assert plan(command)["minimum_bytes"] is None


def run(case, module, without_sink, runners, work):
    chart, spill = bars(work / "chart.csv", 30, 5), work / "spill"
    spill.mkdir()
    options = ["--ohlcv", chart, "--input-tf", "5", "--script-tf", "5", "--outputs", "--spill-dir", spill]
    command = [runners[0], "--so", module, *options]
    if case == "memory":
        flat_memory(command, chart, work)
    elif case == "number":
        one_number(command, chart, work)
    elif case == "bytes":
        same_bytes(runners, module, without_sink, options, chart)
    elif case == "refusals":
        refused(command, spill)
    elif case == "files":
        nothing_stays(command, spill)
    elif case == "open_files":
        open_files(command, options, module, work)
    elif case == "once":
        taken_as_text(command, runners[1], chart, work)
    elif case == "limit_without_sink":
        refused_by_name([runners[0], "--so", without_sink, *options])
    else:
        raise ValueError(case)


if __name__ == "__main__":
    if sys.argv[1] == "change":
        change(sys.argv[2], Path(sys.argv[3]))
    else:
        first, recording, resident, *further = map(Path, sys.argv[2:])
        with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
            run(sys.argv[1], recording, resident, [first, *further], Path(directory))
