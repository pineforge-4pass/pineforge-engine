# SPDX-License-Identifier: Apache-2.0
"""The rows of a report go from the engine's file into the report as they stand: both programs go through
that file one time and take none of its rows apart. The report is, to the byte, the one of a library that
leaves the rows to the program, and so are the words for a file that isn't as the engine wrote it.

usage: test_report_rows_once.py <runner> <strategy library> <the same without pf_report_rows_take_v1>
           <the library that counts allocations>
"""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from test_batch_aux_security import HEADER, MINUTE, START
DOCKER = Path(__file__).resolve().parents[1] / "docker"
sys.path.insert(0, str(DOCKER))
import run_json

RUNNER, LIBRARY, WITHOUT, COUNTER = (str(Path(given).resolve()) for given in sys.argv[1:])
PROGRAMS = {"run_json.py": [sys.executable, "-B", str(DOCKER / "run_json.py")], "pineforge-run": [RUNNER]}
# The time of the run, and how many blocks a file system gives to a file.
VARIES = re.compile(rb'"(elapsed_seconds|used|peak)":[0-9.]+')


def chart(work, count):
    path = work / "bars.csv"
    path.write_text(HEADER + "".join(
        f"{START + i * MINUTE},{100 + i % 7}.25,{108 + i % 7},{99 - i % 5},{101 + i % 5}.5,{1 + i % 3}\n"
        for i in range(count)), encoding="ascii")
    return path


def options(library, path, hold, *more):
    """A run that turns its position over every `hold` bars."""
    return ["--so", library, "--ohlcv", str(path), "--input-tf", "1", "--script-tf", "1", "--run-id", "one",
            "--inputs", json.dumps({"hold": str(hold)}), "--spill-dir", str(path.parent), *more]


def run(program, given, **more):
    result = subprocess.run([*PROGRAMS[program], *given], stdout=subprocess.PIPE, env={**os.environ, **more})
    return result.returncode, VARIES.sub(b"", result.stdout)


def watched(given, change=lambda text: text):
    """A run of run_json.py in this process, and beside its result what it reads of the engine's file and how
    many rows it takes apart. The file gets its text through `change` before the program opens it."""
    seen = {"size": 0, "read": 0, "rows": 0}
    opens, each, begins = (run_json._open_uncached_sink, run_json._bulk_equity_records,
                           run_json._UncachedSinkFile.__init__)

    class Reads:
        def __init__(self, libc):
            self.libc = libc

        def __getattr__(self, name):
            return getattr(self.libc, name)

        def pread(self, *place):
            size = self.libc.pread(*place)
            seen["read"] += size
            return size

    def open_file(path, **more):
        if not seen["size"]:
            text = change(Path(path).read_bytes())
            Path(path).write_bytes(text)
            seen["size"] = len(text) or 1
        return opens(path, **more)

    def begin(file, *more):
        begins(file, *more)
        file.libc = Reads(file.libc)

    def records(reader):
        for record in each(reader):
            seen["rows"] += record.count if isinstance(record, run_json._BulkEquity) else 1
            yield record

    path = Path(given[given.index("--spill-dir") + 1]) / "report.json"
    sys.stdout.flush()
    output = os.dup(1)
    run_json._open_uncached_sink, run_json._bulk_equity_records = open_file, records
    run_json._UncachedSinkFile.__init__ = begin
    try:
        with path.open("wb") as file:
            os.dup2(file.fileno(), 1)
        code = run_json.main(given)
    finally:
        sys.stdout.flush()
        os.dup2(output, 1)
        os.close(output)
        run_json._open_uncached_sink, run_json._bulk_equity_records = opens, each
        run_json._UncachedSinkFile.__init__ = begins
    return (code, VARIES.sub(b"", path.read_bytes())), seen


def allocations(work, given):
    path = work / "allocations"
    path.write_bytes(bytes(8))
    code, _ = run("pineforge-run", given, LD_PRELOAD=COUNTER, ALLOCATION_COUNT=str(path))
    count = int.from_bytes(path.read_bytes(), sys.byteorder)
    assert code == 0 and count, f"NOT COMPARED: exit code {code}, {count} allocations"
    return count


def steps(work):
    for count, hold in ((4_000, 1), (20_000, 20_000)):  # a trade for every bar, and one that never ends
        path = chart(work, count)
        (code, text), seen = watched(options(LIBRARY, path, hold))
        rows = text.count(b'"open_profit":') + text.count(b'"entry_time":')
        assert code == 0 and rows >= (1.9 * count if hold == 1 else count), f"NOT COMPARED: {code}, {rows} rows"
        passes = seen["read"] / seen["size"]
        assert 1 <= passes < 1.1, f"run_json.py reads the engine's file {passes:.2f} times"
        assert not seen["rows"], f"run_json.py takes {seen['rows']} of {rows} rows apart"

        # The runner makes several values of a row that it takes apart. All its other work is in both numbers.
        few, many = (allocations(work, options(library, path, hold)) for library in (LIBRARY, WITHOUT))
        print(f"hold {hold}: {rows} rows, {passes:.3f} times through the file, {few} allocations, not {many}")
        assert many - few > 4 * rows, f"the runner takes rows apart: {few} allocations, not less than {many}"


def same(work):
    path, ends = chart(work, 1000), set()
    for program in PROGRAMS:
        for hold in (1, 40, 1000):
            for more in ((), ("--report-sink", str(work / "rows.ndjson"))):
                one, other = (run(program, options(library, path, hold, *more)) for library in (LIBRARY, WITHOUT))
                assert one[0] == 0 and one == other, (program, hold, more, one[0], other[0])
    # A limit for the work files ends both ways at the same row, or neither. Few trades keep the runs short.
    path = chart(work, 30_000)
    for program in PROGRAMS:
        for limit in range(1_500_000, 12_000_000, 1_500_000):
            one, other = (run(program, options(library, path, 40, "--work-file-limit", str(limit)))
                          for library in (LIBRARY, WITHOUT))
            assert one == other, (program, limit, one[1][:500], other[1][:500])
            ends.add((program, one[0], b'"stage":"assembly"' in one[1]))
    for program in PROGRAMS:
        assert {(program, 0, False), (program, 1, True)} <= ends, f"NOT COMPARED: {sorted(ends)}"


def damages(text):
    """The engine's file with something wrong in it."""
    lines = text.splitlines(keepends=True)
    curve, trade = (3 + next(i for i, line in enumerate(lines) if line.startswith(tag)) for tag in (b'["E"', b'["T"'))
    end, last = len(lines) - 1, lines[-1]

    def put(place, *new):
        return b"".join([*lines[:place], *new, *lines[place + 1:]])

    return {
        "another number in the curve": put(curve, lines[curve].replace(b"]", b"1]")),
        "another number in a trade": put(trade, lines[trade].replace(b".", b"1.", 1)),
        "a number in another spelling": put(curve, lines[curve].replace(b"]", b"0]")),
        "a trade without a quantity": put(trade, re.sub(rb"^((?:[^,]*,){7})[^,]*", rb"\1null", lines[trade])),
        "a missing row of the curve": put(curve),
        "a missing trade": put(trade),
        "a row twice": put(curve, lines[curve], lines[curve]),
        "an empty line": put(curve, b"\n", lines[curve]),
        "half a row": put(trade, lines[trade][:40] + b"\n"),
        "a row of another kind": put(trade, b'["K",1.0]\n', lines[trade]),
        "another count": put(end, last.replace(b'"E":', b'"E":1', 1)),
        "another digest": put(end, last[:-4] + (b"0" if last[-4:-3] != b"0" else b"1") + last[-3:]),
        "no end": put(end),
        "half an end": put(end, last[:40]),
        "an end without its line end": put(end, last[:-1]),
        "something behind the end": put(end, last, b"\n"),
        "another run": put(0, lines[0].replace(b'"one"', b'"two"')),
        "no names": put(0),
        "nothing": b"",
    }


def refusals(work):
    path, names = chart(work, 300), []

    def look(text):
        names.extend(damages(text))
        return text

    (code, _), _ = watched(options(LIBRARY, path, 40), look)
    assert code == 0 and names, f"NOT COMPARED: exit code {code}"
    for name in names:
        one, other = (watched(options(library, path, 40), lambda text: damages(text)[name])[0]
                      for library in (LIBRARY, WITHOUT))
        assert one == other and one[0] == 1, (name, one, other)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        for part in (steps, same, refusals):
            part(Path(directory))
    print("PASS test_report_rows_once")
