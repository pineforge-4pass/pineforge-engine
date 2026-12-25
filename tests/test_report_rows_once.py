# SPDX-License-Identifier: Apache-2.0
"""The rows of a report go from the engine's file into the report as they stand: both programs go through
that file one time and take none of its rows apart. The report is, to the byte, the one of a library that
leaves the rows to the program, and so are the words for a file that isn't as the engine wrote it.
With --outputs that holds for the lists of the recorded values too, and with --report-replay for the file of
the replay: it is gone through beside the report's, and its values stand at the end of the rows. On every way
the summary of the trades is the one of the engine's totals.

usage: test_report_rows_once.py <runner> <the library that counts allocations>
           <strategy library> <the same without pf_report_rows_take_v1>
           [<library that records outputs> <the same without pf_report_rows_take_v1>]
"""
from collections import Counter
from functools import partial
import hashlib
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
import pf_sink
import run_json

RUNNER, COUNTER, LIBRARY, WITHOUT, *RECORDING = (str(Path(given).resolve()) for given in sys.argv[1:])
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


def watched(given, change=lambda text: text, replay=False):
    """A run of run_json.py in this process, and beside its result what it reads of the engine's file, how
    many rows it takes apart and which recorded lines it adds one by one, and how often it opens the file of
    the replay and which of its lines it parses. The file, or with `replay` that one, gets its text through
    `change` before the program opens it."""
    seen = {"size": 0, "read": 0, "rows": 0, "single": Counter(), "replay": Counter()}
    opens, each, begins, adds = (run_json._open_uncached_sink, run_json._bulk_equity_records,
                                 run_json._UncachedSinkFile.__init__, run_json._ReportSink._append_output_record)
    lines = pf_sink.ReplaySinkReader
    starts, parses = lines.__init__, lines.__next__
    folder = Path(given[given.index("--spill-dir") + 1])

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
            changed, = folder.glob("pineforge-report-replay-*") if replay else [Path(path)]
            changed.write_bytes(change(changed.read_bytes()))
            seen["size"] = Path(path).stat().st_size or 1
        return opens(path, **more)

    def begin(file, *more):
        begins(file, *more)
        file.libc = Reads(file.libc)

    def records(reader):
        for record in each(reader):
            seen["rows"] += record.count if isinstance(record, run_json._BulkEquity) else 1
            yield record

    def add(sink, record):
        seen["single"][record.tag] += 1
        adds(sink, record)

    def start(reader, *path, **more):
        seen["replay"]["opened"] += 1
        starts(reader, *path, **more)

    def parse(reader):
        record = parses(reader)
        seen["replay"][record.tag] += 1
        return record

    path = folder / "report.json"
    sys.stdout.flush()
    output = os.dup(1)
    run_json._open_uncached_sink, run_json._bulk_equity_records = open_file, records
    run_json._UncachedSinkFile.__init__, run_json._ReportSink._append_output_record = begin, add
    lines.__init__, lines.__next__ = start, parse
    try:
        with path.open("wb") as file:
            os.dup2(file.fileno(), 1)
        code = run_json.main(given)
    finally:
        sys.stdout.flush()
        os.dup2(output, 1)
        os.close(output)
        run_json._open_uncached_sink, run_json._bulk_equity_records = opens, each
        run_json._UncachedSinkFile.__init__, run_json._ReportSink._append_output_record = begins, adds
        lines.__init__, lines.__next__ = starts, parses
    return (code, VARIES.sub(b"", path.read_bytes())), seen


def allocations(work, given):
    path = work / "allocations"
    path.write_bytes(bytes(8))
    code, _ = run("pineforge-run", given, LD_PRELOAD=COUNTER, ALLOCATION_COUNT=str(path))
    count = int.from_bytes(path.read_bytes(), sys.byteorder)
    assert code == 0 and count, f"NOT COMPARED: exit code {code}, {count} allocations"
    return count


def steps(work, *more):
    for count, hold in ((4_000, 1), (20_000, 20_000)):  # a trade for every bar, and one that never ends
        path = chart(work, count)
        (code, text), seen = watched(options(LIBRARY, path, hold, *more))
        rows = text.count(b'"open_profit":') + text.count(b'"entry_time":')
        assert code == 0 and rows >= (1.9 * count if hold == 1 else count), f"NOT COMPARED: {code}, {rows} rows"
        passes, replay = seen["read"] / seen["size"], dict(seen["replay"])
        assert 1 <= passes < 1.1, f"run_json.py reads the engine's file {passes:.2f} times"
        assert not seen["rows"], f"run_json.py takes {seen['rows']} of {rows} rows apart"
        # Of the replay's file only the line with the three sums is no row.
        assert replay == ({"opened": 1, "S": 1} if more else {}), f"run_json.py reads the replay's file: {replay}"

        # The runner makes several values of a row that it takes apart. All its other work is in both numbers.
        few, many = (allocations(work, options(library, path, hold, *more)) for library in (LIBRARY, WITHOUT))
        print(f"hold {hold} {more}: {rows} rows, {passes:.3f} times through the file, {few} allocations, "
              f"not {many}")
        assert many - few > 4 * rows, f"the runner takes rows apart: {few} allocations, not less than {many}"


def recorded(work):
    """What a run records goes the same way. Only a line that a report shows in other words than the file is
    taken by itself: an event, the constants, and a row with a colour that isn't whole."""
    count = 20_000
    path = chart(work, count)
    os.environ.update(TEST_EVENT_EVERY="1000", TEST_CURVE="yes")
    (code, text), seen = watched(options(RECORDING[0], path, 1, "--outputs"))
    rows = [text.count(b'"open_profit":'),
            text.partition(b'"open_ms":[')[2].partition(b"]")[0].count(b",") + 1]
    assert code == 0 and rows == [count, count], f"NOT COMPARED: exit code {code}, {rows} rows"
    passes, single = seen["read"] / seen["size"], dict(seen["single"])
    print(f"with outputs: {sum(rows)} rows, {passes:.3f} times through the file, {single} by themselves")
    assert 1 <= passes < 1.1, f"run_json.py reads the engine's file {passes:.2f} times"
    assert not seen["rows"], f"run_json.py takes {seen['rows']} of {sum(rows)} rows apart"
    assert single == {"V": 21, "O": 20, "K": 1}, f"run_json.py adds other lines one by one: {single}"


def same(work, libraries, runs, limits, *more):
    path, ends = chart(work, 1000), set()
    named = ["--report-sink", str(work / "rows.ndjson")]
    if "--report-replay" in more:
        named += ["--report-replay-sink", str(work / "replay.ndjson")]
    for program in PROGRAMS:
        for hold, shape in runs:
            for sink in ([], named):
                one, other = (run(program, options(library, path, hold, *more, *sink), **shape)
                              for library in libraries)
                assert one[0] == 0 and one == other, (program, hold, shape, sink, one[0], other[0])
    if not limits:
        return
    # A limit for the work files ends both ways at the same row, or neither. Few trades keep the runs short.
    path = chart(work, 30_000)
    for program in PROGRAMS:
        for limit in limits:
            one, other = (run(program, options(library, path, 40, *more, "--work-file-limit", str(limit)))
                          for library in libraries)
            assert one == other, (program, limit, one[1][:500], other[1][:500])
            ends.add((program, one[0], b'"stage":"assembly"' in one[1]))
    for program in PROGRAMS:
        assert {(program, 0, False), (program, 1, True)} <= ends, f"NOT COMPARED: {sorted(ends)}"


def totals(work):
    """The summary counts the trades that the engine's own totals count, on every way to a report. A native
    program can have them count the position that is still open at the end. The numbers are those that 1.16.0
    prints for this program."""
    sink, printed = work / "rows", work / "printed.json"
    named, stream = ["--report-sink", str(sink)], ["--report-sink-fd", "99"]  # 5 is kept for the scratch area
    ways = [(library, more) for library in (LIBRARY, WITHOUT) for more in ([], ["--report-replay"])]
    ways += [(LIBRARY, more) for more in (named, [*named, "--report-sink-format", "2"], stream)]
    again = [sys.executable, "-B", str(DOCKER / "pineforge_sink_to_json.py"), "--in", str(sink),
             "--stdout-json", str(printed), "--out", "-", "--max-bytes", "1000000"]
    # Turned over every seven bars, each closed trade ends even. The open one wins, or it loses.
    for count, trades, won, lost, net in ((300, 43, 1, 0, 4.25), (293, 42, 0, 1, -2.25)):
        path = chart(work, count)
        wanted = {"total_trades": trades, "wins": won, "losses": lost, "win_rate_pct": round(won / trades * 100, 4),
                  "net_pnl": net, "avg_trade": net / trades, "best_trade": max(net, 0), "worst_trade": min(net, 0)}
        for program, command in PROGRAMS.items():
            for library, more in ways:
                sink.unlink(missing_ok=True)
                reader, writer = os.pipe()  # it has room for all rows
                os.dup2(writer, 99)
                result = subprocess.run([*command, *options(library, path, 7, *more)], stdout=subprocess.PIPE,
                                        pass_fds=[99], env={**os.environ, "TEST_OPEN_COUNTS": "yes"})
                for end in (reader, writer, 99):
                    os.close(end)
                report = json.loads(result.stdout)
                assert result.returncode == 0, (program, library, more, report)
                summary, engine = report["summary"], report["metrics"]["all"]
                counted = tuple(engine[name] for name in ("num_trades", "num_wins", "num_losses", "net_profit"))
                assert counted == (trades, won, lost, net), f"NOT COMPARED: {counted}"
                assert {name: summary[name] for name in wanted} == wanted, (program, library, more, summary)
                if more is named:  # the rows in the file and what was printed make the whole report again
                    printed.write_bytes(result.stdout)
                    made = subprocess.run(again, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                    whole = json.loads(made.stdout)
                    both = whole["summary"], whole["metrics"]["all"]
                    assert both == (summary, engine), (program, both, made.stderr)


def replaced(lines, place, *new):
    """The file with other lines in the place of one."""
    return b"".join([*lines[:place], *new, *lines[place + 1:]])


def damages(text):
    """The engine's file with something wrong in it."""
    lines = text.splitlines(keepends=True)
    curve, trade = (3 + next(i for i, line in enumerate(lines) if line.startswith(tag)) for tag in (b'["E"', b'["T"'))
    end, last, put = len(lines) - 1, lines[-1], partial(replaced, lines)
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


def recorded_damages(text):
    """The same for the lines of recorded outputs."""
    lines = text.splitlines(keepends=True)
    row = [i for i, line in enumerate(lines) if line.startswith(b'["O"')][4]
    event, constants = (next(i for i, line in enumerate(lines) if line.startswith(tag)) for tag in (b'["V"', b'["K"'))
    put = partial(replaced, lines)
    return {
        "another number of a row": put(row, lines[row].replace(b'["O",4,', b'["O",5,')),
        "another time": put(row, re.sub(rb"^((?:[^,]*,){2})[^,]*", rb"\g<1>7", lines[row])),
        "another value": put(row, lines[row].replace(b"]", b"1]")),
        "a value in another spelling": put(row, lines[row].replace(b"]", b"0]")),
        "a colour that isn't whole": put(row, lines[row].replace(b"16777215.0", b"16777215.5")),
        "a colour below zero": put(row, lines[row].replace(b"16777215.0", b"-1.0")),
        "a value less": put(row, lines[row][:lines[row].rindex(b",")] + b"]\n"),
        "a value more": put(row, lines[row].replace(b"]", b",1.0]")),
        "a missing row": put(row),
        "a row twice": put(row, lines[row], lines[row]),
        "half a row": put(row, lines[row][:20] + b"\n"),
        "another event": put(event, re.sub(rb'^(\["V",)[0-9]+', rb"\g<1>77", lines[event])),
        "a missing event": put(event),
        "half an event": put(event, lines[event][:20] + b"\n"),
        "other constants": put(constants, b'["K",1.0,2.0]\n'),
        "constants twice": put(constants, lines[constants], lines[constants]),
        "no constants": put(constants),
    }


def replay_damages(text):
    """The same for the lines of a replay's file."""
    lines = text.splitlines(keepends=True)
    point, trade = (3 + next(i for i, line in enumerate(lines) if line.startswith(tag)) for tag in (b'["Q"', b'["R"'))
    end, last, put = len(lines) - 1, lines[-1], partial(replaced, lines)
    sums = lines[end - 1]
    other = re.sub(rb"^((?:[^,]*,){2})[^,]*", rb"\g<1>7.0", sums)
    fresh = hashlib.sha256(b"".join([*lines[:end - 1], other])).hexdigest().encode("ascii")
    return {
        # Only the engine itself has the word against these sums, for the digest is theirs.
        "other sums and their digest": b"".join([*lines[:end - 1], other, re.sub(
            rb'("sha256":")[^"]*', rb"\g<1>" + fresh, last, count=1)]),
        "another number of a point": put(point, lines[point].replace(b'["Q",3,', b'["Q",4,')),
        "another time": put(point, re.sub(rb"^((?:[^,]*,){2})[^,]*", rb"\g<1>7", lines[point])),
        "another value of a point": put(point, lines[point].replace(b"]", b"1]")),
        "a value in another spelling": put(point, lines[point].replace(b"]", b"0]")),
        "a value less": put(point, lines[point][:lines[point].rindex(b",")] + b"]\n"),
        "a value more": put(point, lines[point].replace(b"]", b",0.0]")),
        "another trade": put(trade, lines[trade].replace(b'["R",4,', b'["R",5,')),
        "another place of a trade": put(trade, lines[trade].replace(b'["R",4,3,', b'["R",4,2,')),
        "a trade that is still open": put(trade, lines[trade].replace(b'["R",4,3,', b'["R",4,null,')),
        "a part of a trade": put(trade, b'["R",4,3,"7",0,2,[],1,2.0,4.0,1.0,1.0,1.0,1.0,null,null]\n'),
        "a missing point": put(point),
        "a missing trade": put(trade),
        "a point twice": put(point, lines[point], lines[point]),
        "an empty line": put(point, b"\n", lines[point]),
        "half a point": put(point, lines[point][:20] + b"\n"),
        "other sums": put(end - 1, sums.replace(b'["S",', b'["S",1')),
        "sums twice": put(end - 1, sums, sums),
        "no sums": put(end - 1),
        "another count": put(end, last.replace(b'"Q":', b'"Q":1', 1)),
        "another digest": put(end, re.sub(rb'("sha256":")[^"]*', rb"\g<1>" + b"0" * 64, last, count=1)),
        "another report": put(end, re.sub(rb'("base_sha256":")[^"]*', rb"\g<1>" + b"0" * 64, last)),
        "no end": put(end),
        "half an end": put(end, last[:40]),
        "an end without its line end": put(end, last[:-1]),
        "something behind the end": put(end, last, b"\n"),
        "another run": put(0, lines[0].replace(b'"one"', b'"two"')),
        "no names": put(0),
        "no names of rows": put(0, re.sub(rb',\{"type":"Q".*\}\]\}', b"]}", lines[0])),
        "nothing": b"",
    }


def refusals(work, libraries, wrong, *more):
    path, names, replay = chart(work, 300), {}, wrong is replay_damages

    def look(text):
        names.update((name, changed != text) for name, changed in wrong(text).items())
        return text

    (code, _), _ = watched(options(libraries[0], path, 40, *more), look, replay)
    assert code == 0 and names and all(names.values()), f"NOT COMPARED: exit code {code}, {names}"
    for name in names:
        one, other = (watched(options(library, path, 40, *more), lambda text: wrong(text)[name], replay)[0]
                      for library in libraries)
        assert one == other and one[0] == 1, (name, one, other)


def other_profits(work):
    """The rows of a program that changes them behind the account's back are no exact replay. run_json.py
    refuses them, though every line is as the engine wrote it."""
    path = chart(work, 300)
    for program in PROGRAMS:
        one, other = (run(program, options(library, path, 40, "--report-replay"), TEST_OTHER_PROFIT="1")
                      for library in (LIBRARY, WITHOUT))
        assert one == other, (program, one, other)
        assert program != "run_json.py" or (one[0] == 1 and b"replay mismatch" in one[1]), one


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        folder = Path(directory)
        steps(folder)
        same(folder, (LIBRARY, WITHOUT), [(hold, {}) for hold in (1, 40, 1000)],
             range(1_500_000, 12_000_000, 1_500_000))
        totals(folder)
        refusals(folder, (LIBRARY, WITHOUT), damages)
        steps(folder, "--report-replay")
        same(folder, (LIBRARY, WITHOUT), [(hold, {}) for hold in (1, 40, 1000)], (), "--report-replay")
        refusals(folder, (LIBRARY, WITHOUT), replay_damages, "--report-replay")
        other_profits(folder)
        if RECORDING:
            recorded(folder)
            same(folder, RECORDING, [(1, shape) for shape in (
                {"TEST_EVENT_EVERY": "7"}, {"TEST_SERIES": "100"}, {"TEST_SERIES": "0"}, {"TEST_ROWS": "0"})],
                range(4_000_000, 28_000_000, 4_000_000), "--outputs")
            refusals(folder, RECORDING, recorded_damages, "--outputs")
    print("PASS test_report_rows_once")
