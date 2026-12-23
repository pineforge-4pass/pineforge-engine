# SPDX-License-Identifier: Apache-2.0
"""--report-sink-format 2: both batch programs write a run into one binary file.

docs/pages/result-file.md has the form of the file. The values in its rows are checked where the
library writes them (tests/test_report_sink_blocks_run.cpp). Here it is the file as a whole, the
report in it, what is printed, and that both programs write and print the same bytes.

usage: test_batch_result_file.py CASE pineforge-run MODULE [PLANNER]
"""
from concurrent.futures import ThreadPoolExecutor
import hashlib
from importlib import metadata
import json
import os
from pathlib import Path
import shlex
import struct
import sys
import tempfile

from test_batch_aux_security import MINUTE, START
from test_batch_memory_limit import RUN_JSON, USAGE, launch
from test_batch_process_memory import HIGH_WATER, JAILED, NO_FILES, area, bars, failure, measured, plan, without
import test_native_run_bytes as proof

SCRIPT = [sys.executable, "-B", RUN_JSON]
# The same program with a clock that says what the test wants, as that of the runner does.
TIMED_SCRIPT = [sys.executable, "-B", proof.__file__, "--reference"]
FORMAT = ["--report-sink-format", "2"]
# The supervisor starts its program with no descriptor of the caller. So this one comes first, makes
# the area of a jailed run, and then becomes the program.
AREA = """
import fcntl, os, sys
os.environ.update(PF_SCRATCH_ARENA_FD="5", PF_SCRATCH_ARENA_BYTES=sys.argv[1])
area = os.memfd_create("scratch-area", os.MFD_ALLOW_SEALING)
os.ftruncate(area, int(sys.argv[1]))
fcntl.fcntl(area, 1033, 7)  # F_ADD_SEALS: its size stays as it is
os.dup2(area, 5)
os.execv(sys.argv[2], sys.argv[2:])
"""
HEAD = struct.Struct("<8sHHIQQ8sII")
TABLES = {"E": "equity", "T": "trades", "O": "series", "V": "events", "K": "constant", "X": "trace", "H": "hashes"}
try:  # run_json.py asks for the installed version itself
    VERSION = {"PINEFORGE_CODEGEN_VERSION": metadata.version("pineforge-codegen")}
except metadata.PackageNotFoundError:
    VERSION = {}


def clock(options):
    readings = proof.script_for([str(option) for option in options])
    return {"PF_BATCH_CLOCK": " ".join(f"{kind} {value}" for kind, value in readings), "PF_BATCH_DIAGNOSTIC_FD": "2"}


def in_file(program, options, work, expected=0, settings=()):
    """What a program prints, and what is in its result file."""
    path = work / "run.pfr"
    printed = launch([*program, *options, "--report-sink", path, *FORMAT], expected,
                     extra={**VERSION, **({} if expected else clock(options)), **dict(settings)})
    return printed, path.read_bytes() if path.exists() else b""


def in_pipe(program, options, work, start=None, reader=Path.read_bytes):
    """What a program prints, and what came out of the pipe that it writes into."""
    pipe = work / "pipe"
    if not pipe.exists():
        os.mkfifo(pipe)
    start = start or (lambda command: launch(command, 0, extra={**VERSION, **clock(options)}))
    with ThreadPoolExecutor(1) as other:
        sent = other.submit(reader, pipe)
        printed = start(["/bin/sh", "-c", 'exec "$@" 9>"$0"', pipe, *program, *options,
                         "--report-sink-fd", "9", *FORMAT])
        return printed, sent.result()


def refused_pipe(program, options, work, reader=Path.read_bytes, **settings):
    return in_pipe(program, options, work, lambda command: launch(command, 1, extra={**VERSION, **settings}), reader)


def blocks(data):
    """Kind, rows, content and end of each block."""
    found, at = [], 0
    while at < len(data):
        magic, version, flags, head, length, rows, kind, columns, zero = HEAD.unpack_from(data, at)
        assert (magic, version, flags, head, zero) == (b"PFRESULT", 1, 0, 48 + 4 * columns, 0), (at, data[at:at + 48])
        assert head <= length <= len(data) - at, (at, length, len(data))
        found.append((kind.rstrip(b"\0").decode("ascii"), rows, data[at + head:at + length], at + length))
        at += length
    return found


def whole(data, printed):
    """Checks a whole file but for the values in its rows. Returns where the library's part ends."""
    found = blocks(data)
    kinds = [kind for kind, *_ in found]
    assert kinds[0] == "head" and kinds[-3:] == ["end", "report", "end"], kinds
    assert not {"head", "report", "end"} & set(kinds[1:-3]), kinds
    assert all(found[at][1] == 1 for at in (0, -3, -2, -1)), [rows for _, rows, *_ in found]
    assert found[-2][2] == printed, "the file has another report than the one that was printed"
    head = json.loads(found[0][2])
    assert list(head) == ["schema", "version", "run_id", "engine", "tables", "origin"], head
    counts = dict.fromkeys(head["tables"], 0)
    for kind, rows, *_ in found[1:-3]:
        counts[kind] += rows

    begin, before = 0, b""
    for (_, _, content, end), more in ((found[-3], 1), (found[-1], 0)):
        listed = b"".join(struct.pack("<8sQ", name.encode(), rows) for name, rows in counts.items())
        assert content[:-32] == struct.pack("<II", more, len(counts)) + listed, (more, content, counts)
        assert content[-32:] == hashlib.sha256(before + data[begin:end - 32]).digest(), more
        begin, before = end, content[-32:]

    report = json.loads(printed)
    told = dict(report["report_sink"])
    told.pop("path", None)
    assert list(told.items()) == [("schema", "pineforge-result"), ("version", 1), ("run_id", head["run_id"]),
                                  ("counts", counts), ("sha256", found[-3][2][-32:].hex())], (told, counts)
    provenance = report["fingerprint"]["provenance"]
    assert head["origin"] == {name: provenance[name] for name in ("codegen", "feed")}, (head, provenance)
    return found[-3][3]


def but_for_the_sink(printed):
    return [(name, value) for name, value in json.loads(printed).items() if name != "report_sink"]


def both_forms(runner, options, work):
    """A file and a pipe from both programs, and the text form beside them. Returns its counts."""
    printed, data = in_file([runner], options, work)
    rows = whole(data, printed)
    assert (printed, data) == in_file(TIMED_SCRIPT, options, work), "not what run_json.py prints and writes"

    told, sent = in_pipe([runner], options, work)
    assert whole(sent, told) == rows and sent[:rows] == data[:rows], "other rows in the pipe than in the file"
    assert "path" not in json.loads(told)["report_sink"], told
    assert but_for_the_sink(told) == but_for_the_sink(printed), (told, printed)
    assert (told, sent) == in_pipe(TIMED_SCRIPT, options, work), "not what run_json.py prints and sends"

    lines = work / "run.sink"
    usual = launch([runner, *options, "--report-sink", lines], 0, extra={**VERSION, **clock(options)})
    counts = json.loads(lines.read_bytes().splitlines()[-1])["counts"]
    print(f"{len(data)} bytes, {lines.stat().st_size} in the text form, rows {counts}", flush=True)
    assert {TABLES[tag]: count for tag, count in counts.items()} == json.loads(printed)["report_sink"]["counts"]
    assert list(json.loads(usual)) == list(json.loads(printed)), "another place for report_sink"
    assert but_for_the_sink(usual) == but_for_the_sink(printed), (usual, printed)
    return counts


def trades(runner, options, work):
    source = Path(__file__).with_name("batch_cash_fee_strategy.cpp")
    options = [*options, "--generated-cpp", source, "--transpiled", "true"]
    counts = both_forms(runner, options, work)
    assert counts["E"] and counts["T"] == 2, f"NOT COMPARED: {counts}"
    codegen = json.loads(blocks((work / "run.pfr").read_bytes())[0][2])["origin"]["codegen"]
    assert codegen["generated_cpp_sha256"] == hashlib.sha256(source.read_bytes()).hexdigest(), codegen
    assert codegen["transpiled_from_pine"] is True, codegen


def outputs(runner, options, work):
    counts = both_forms(runner, [*options, "--outputs"], work)
    assert counts["O"] == 5_000 and counts["V"] and counts["K"] == 1, f"NOT COMPARED: {counts}"


def replay(runner, options, work):
    """The companion of a result file names the check sum of its rows."""
    companion = work / "replay.sink"
    options = [*options, "--report-replay", "--report-replay-sink", companion]
    kept = []
    for program in ([runner], TIMED_SCRIPT):
        printed, data = in_file(program, options, work)
        whole(data, printed)
        kept.append((printed, data, companion.read_bytes()))
    assert kept[0] == kept[1], "not what run_json.py prints and writes"
    assert json.loads(printed)["report_sink"]["sha256"].encode() in kept[0][2]


def bench(runner, options, work):
    """The file has the rows of one run."""
    printed, data = in_file([runner], options, work)
    rows = whole(data, printed)
    options = [*options, "--bench", "--warmup", "1", "--repeats", "2"]
    timed = in_file([runner], options, work)
    assert "timing" in json.loads(timed[0])["diagnostics"], timed[0]
    assert whole(*reversed(timed)) == rows and timed[1][:rows] == data[:rows]
    assert timed == in_file(TIMED_SCRIPT, options, work), "not what run_json.py prints and writes"


def window(runner, module, planner, work):
    """A selected window, with the phases that both programs tell."""
    inventory = work / "inventory.json"
    inventory.write_text(json.dumps({
        "schema": "pineforge-request-feed-inventory/v1", "source_sha256": "0" * 64,
        "artifact_sha256": hashlib.sha256(module.read_bytes()).hexdigest(),
        "primary_chart_timeframe": "60", "entries": []}), encoding="utf-8")
    os.environ["PINEFORGE_REPLAY_RQ_PLANNER"] = str(planner)
    proof.pair(runner, [str(option) for option in (
        "--so", module, "--ohlcv", bars(work / "chart.csv", 360, 1), "--input-tf", 1, "--script-tf", 60,
        "--inputs", json.dumps({"shape": "zero"}), "--run-id", "window",
        "--report-policy", "selected-window/v1", "--request-feed-inventory", inventory,
        "--fed-start-ms", START, "--window-start-ms", START + 180 * MINUTE,
        "--window-end-ms", START + 360 * MINUTE, "--preroll-bars", 2,
        "--report-sink", "primary.ndjson", *FORMAT)], work / "pair")
    side = work / "pair" / "native"
    whole((side / "primary.ndjson").read_bytes(), (side / "stdout.json").read_bytes())


def jailed(runner, options, work):
    """A jailed run may write no file, but it may write into a pipe."""
    options = [*options, "--outputs", *JAILED]
    settings = {**VERSION, **clock(options), **area(plan([runner, *options])["scratch_area_bytes"])}

    def start(command):
        output, code, _ = measured([*NO_FILES, *command], work, settings)
        assert code == 0, output[:2000]
        return output

    one, other = (in_pipe(program, options, work, start) for program in ([runner], TIMED_SCRIPT))
    rows = whole(*reversed(one))
    assert whole(*reversed(other)) == rows and one[1][:rows] == other[1][:rows], "other rows than from run_json.py"
    assert without(one[0], HIGH_WATER) == without(other[0], HIGH_WATER), (one[0], other[0])


def under_supervisor(program, options, side, **settings):
    """The report and the file that a supervisor hands over, and what it says about the run."""
    status, end = proof.capture_release([str(part) for part in program], [*map(str, options), *FORMAT], side,
                                        inherited=True, supervised=True, reference_side=True, **settings)
    # It always ends with 1 here: a test can't show it that the machine is isolated.
    assert status == 1 and end, (status, (side / "stderr.txt").read_bytes()[-2000:])
    return (side / "stdout.json").read_bytes(), (side / "sink.ndjson").read_bytes(), end


def supervised(runner, options, work):
    """A supervisor hands over the file that the program wrote, and nothing of a run that was stopped."""
    options = [*options, "--outputs"]
    printed, data = in_file([runner], options, work)
    rows = whole(data, printed)
    size = plan([runner, *options, *JAILED])["scratch_area_bytes"]
    for profile, first in (([], []), (JAILED, [sys.executable, "-I", "-S", "-c", AREA, size])):
        reports = []
        for name, program in (("native", [runner]), ("script", TIMED_SCRIPT)):
            told, sent, end = under_supervisor([*first, *program], [*options, *profile],
                                               work / "-".join([name, *profile[1:]]), planned_sink=2 * len(data))
            assert end["failure"] is None and end["producer"]["exit_status"] == 0, (end, told)
            assert whole(sent, told) == rows and sent[:rows] == data[:rows], "other rows than without a supervisor"
            assert end["sink_verification"]["sha256"] == json.loads(told)["report_sink"]["sha256"], (end, told)
            reports.append(without(told, HIGH_WATER))
        assert reports[0] == reports[1], "not what run_json.py prints"

    os.environ["TEST_STOP_AT"] = "4500"
    for name, program in (("native", [runner]), ("script", SCRIPT)):
        told, sent, end = under_supervisor(program, options, work / f"{name}-stopped", negative=True)
        assert end["channels"]["sink"]["accepted_bytes"], f"NOT COMPARED: the program wrote nothing: {end}"
        assert json.loads(told)["code"] == "run_aborted" and sent == b"", (told, len(sent))
        assert end["failure"]["code"] == "run_producer_failed", end


def stopped(runner, options, work):
    """A run that is stopped leaves the rows that it had, and no end behind them."""
    options, settings = [*options, "--outputs"], {"TEST_STOP_AT": "4500"}
    for program in ([runner], SCRIPT):
        for printed, data in (in_file(program, options, work, 1, settings),
                              refused_pipe(program, options, work, **settings)):
            told = json.loads(printed)
            assert (told["code"], told["args"]) == (
                "run_aborted", {"bars_count": 4501, "strategy_started": True}), told
            kinds = {kind for kind, *_ in blocks(data)}
            assert kinds >= {"head", "series"} and not kinds & {"report", "end"}, kinds


def sink_failure(words, reason):
    return {"engine": "pineforge", "error": f"report sink {words}", "code": "report_sink_failed",
            "args": {"reason": reason}, "reason": reason}


def full(runner, options, work):
    """Without room for the report the file ends again where the library's part does."""
    # The library writes its part in whole pages, and run_json.py the file of its own that keeps the
    # report. Both have to fit under the limit, and only the whole result may not. With a name of one
    # page, which is in the rows' part and in the report, it is longer than the pages of either.
    options = [*options[:-1], "n" * 4096]  # the name stands last
    printed, data = in_file([runner], options, work)
    rows = whole(data, printed)
    room = max(-(-size // 4096) * 8 for size in (rows, len(printed)))  # blocks of 512 bytes
    assert room * 512 < len(data), f"NOT COMPARED: {rows} bytes of rows and {len(printed)} of the report"
    disk = ["/bin/sh", "-c", 'trap "" XFSZ; ulimit -f "$0"; exec "$@"', str(room)]
    limited = [*options, "--work-file-limit"]
    timed = clock(options)  # a run that measures its own time has a report of another length
    used = json.loads(in_file([runner], [*limited, "1"], work, 1, timed)[0])["args"]["used"]  # the report included
    assert in_file([runner], [*limited, str(used)], work) == (printed, data), f"{used} bytes are not enough"
    for program in ([runner], TIMED_SCRIPT):
        answer, left = in_file([*disk, *program], options, work, 1, timed)
        assert json.loads(answer) == sink_failure("write failed: File too large", "sink_io"), answer
        assert left == data[:rows], (len(left), rows)

        answer, left = in_file(program, [*limited, str(used - 1)], work, 1, timed)
        told = json.loads(answer)
        assert told["code"] == "run_resource_quota_exceeded", told
        wanted = {"resource": "scratch_bytes", "stage": "assembly", "artifact": "sink", "limit": used - 1,
                  "requested": len(data) - rows}
        assert {name: told["args"][name] for name in wanted} == wanted, told
        assert left == data[:rows], (len(left), rows)


def reader_gone(runner, options, work):
    """The reader of the pipe leaves when it has the rows, so nobody takes the report."""
    printed, data = in_file([runner], options, work)
    rows, gone = whole(data, printed), work / "gone"
    wait = shlex.join(["sh", "-c", 'until [ -e "$0" ]; do sleep 0.01; done', str(gone)])

    def reader(pipe):
        taken = b""
        with pipe.open("rb", buffering=0) as stream:
            while len(taken) < rows and (more := stream.read(rows - len(taken))):
                taken += more
        gone.touch()
        return taken

    for program in ([runner], SCRIPT):
        answer, taken = refused_pipe(program, options, work, reader, TEST_AFTER_REPORT=wait)
        gone.unlink()
        assert taken == data[:rows], "NOT COMPARED: the reader has not seen all rows"
        assert answer.count(b"\n") == 1 and json.loads(answer) == sink_failure(
            "write failed: Broken pipe", "sink_peer_closed"), answer


def old_library(runner, options, work):
    """A library that only knows the text form has to be compiled again. It still writes that form."""
    wanted = {"engine": "pineforge", "error": "the strategy library only knows the text form of a report sink; "
              "compile it again with this engine to use --report-sink-format 2",
              "code": "strategy_library_incompatible", "args": {"reason": "abi_mismatch"}}
    for program in ([runner], SCRIPT):
        for answer, data in (in_file(program, options, work, 1), refused_pipe(program, options, work)):
            assert json.loads(answer) == wanted and not data, (answer, data)
        launch([*program, *options, "--report-sink", work / "run.sink"], 0)


def usage(runner, options, work):
    words = "error: --report-sink-format 2 requires --report-sink PATH or --report-sink-fd N"
    for program in ([runner], SCRIPT):
        assert failure([*program, *options, *FORMAT], 2) == (USAGE, words), program


def run(case, runner, module, planner=None):
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        work = Path(directory)
        if case == "window":
            return window(runner, module, planner, work)
        count = 5_000 if case in ("outputs", "jailed", "supervised", "stopped") else 10  # more rows than a block takes
        globals()[case](runner, ["--so", module, "--ohlcv", bars(work / "chart.csv", count, 1), "--input-tf", "1",
                                 "--script-tf", "1", "--run-id", "run 1"], work)


if __name__ == "__main__":
    run(sys.argv[1], *map(Path, sys.argv[2:]))
