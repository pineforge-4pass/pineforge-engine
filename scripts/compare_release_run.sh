#!/usr/bin/env bash
# From the engine root: bash scripts/compare_release_run.sh PREFIX BUILD OUTPUT
# The comparison host supplies clocks and inherited descriptors. Only the test program takes a clock:
# copy BUILD/bin/pineforge-run-test to PREFIX/bin/pineforge-run first.
set -euo pipefail
exec python3 -B -u - "${1:?install prefix}" "${2:?build directory}" "${3:?new output directory}" <<'PY'
import csv
import importlib.metadata
import json
import os
from pathlib import Path
import re
import subprocess
import sys

root = Path.cwd()


def checked(path):
    path = path.absolute()
    for candidate in (path, path.resolve()):
        if (set(candidate.parts) & {".ssh", ".aws", ".codex"} or
                any(p.endswith(".env") for p in candidate.parts) or
                any(p in str(candidate) + "/" for p in ("/.config/zsh/keys/", "/.config/pineforge/"))):
            sys.exit("NOT COMPARED: input path restricted / permitted")
    return path


def input_file(path):
    path = checked(path)
    print("input", path)
    if not path.is_file() or not path.stat().st_size:
        sys.exit(f"NOT COMPARED: {path} missing or empty / nonempty file")
    return path


prefix, build, output = map(lambda value: checked(Path(value)), sys.argv[1:])
helper = input_file(root / "tests/test_native_run_bytes.py")
cases = input_file(root / "_inputs/proof-cases.txt")
entry = input_file(prefix / "bin/entrypoint.sh")
baseline = input_file(prefix / "bin/entrypoint-base.sh")
legacy = input_file(prefix / "bin/run_json.py")
binary = input_file(prefix / "bin/pineforge-run")
program = input_file(build / "bin/pineforge-run-test")
planner = input_file(prefix / "lib/libpineforge_window_plan.so")
modules = [input_file(build / "lib" / name) for name in ("replay_rq_strategy.so", "replay_strategy.so")]
for path in ("run_json.py", "pf_sink.py", "run_phase_transport.py", "run_execution_observer.py",
             "selected_window_plan.py", "selected_window_report.py", "request_feed_inventory.py",
             "pineforge_report_supervise.py", "pineforge_report_deadlines.py",
             "pineforge_sink_finalize.py", "pineforge_result_file.py", "run_failure_codes.json"):
    input_file(root / "docker" / path)
for path in ("bind_compiled_inventory.py", "pf_bars.py", "pineforge_report_supervise.py", "pineforge_report_deadlines.py",
             "pineforge_sink_finalize.py", "pf_sink.py", "pineforge_result_file.py", "run_failure_codes.json"):
    input_file(prefix / "bin" / path)
sys.path[:0] = [str(helper.parent), str(root / "docker")]
import test_native_run_bytes as proof

require = proof.require
require(proof.signature(legacy) == proof.signature(proof.REFERENCE), "reference script",
        proof.signature(legacy), proof.signature(proof.REFERENCE))
require(proof.signature(binary) == proof.signature(program), "test program",
        proof.signature(binary), proof.signature(program))
ids = proof.signed_ids(cases)
golden = proof.source_module("scripts/check_replay_off_golden.py")
rq = proof.source_module("docker/replay_rq_support.py")
engine = proof.source_module("tests/test_run_json_replay_engine.py")
output.mkdir()
os.environ["PINEFORGE_REPLAY_RQ_PLANNER"] = str(planner)
try:
    os.environ["PINEFORGE_CODEGEN_VERSION"] = importlib.metadata.version("pineforge-codegen")
except importlib.metadata.PackageNotFoundError:
    os.environ["PINEFORGE_CODEGEN_VERSION"] = "unknown"


def trace_command(directory):
    return ["strace", "-ff", "-qq", "-s", "4096", "-e", "trace=execve", "-o", str(directory / "exec.log")]


def check_producer(directory, supervised=False):
    calls = [line for log in directory.glob("exec.log.*") for line in log.read_text().splitlines()
             if re.search(r"=\s*0$", line)]
    launched = [line for line in calls if f'execve("{binary}",' in line]
    legacy = [line for line in calls if "run_json.py" in line]
    print("release producer:", binary, "launches:", len(launched), "Python report launches:", len(legacy))
    require(not legacy, "Python report launches", len(legacy), 0)
    expected = 2 if supervised else 1
    require(len(launched) == expected, "installed binary launches", len(launched), expected)


# Observe only the reference report's own clock calls. Supply the readings to
# the installed driver before it runs; neither output is parsed and rewritten.
observer = output / "sitecustomize.py"
observer.write_text(r'''
import os
import sys
import time

if sys.argv[0] == os.environ.get("PF_REFERENCE_SCRIPT"):
    original = time.time
    def observed():
        value = original()
        if sys._getframe(1).f_globals.get("__file__") == sys.argv[0]:
            with open(os.environ["PF_REFERENCE_CLOCK"], "a", encoding="ascii") as stream:
                stream.write(f"wall {value!r}\n")
        return value
    time.time = observed
''', encoding="ascii")
input_file(observer)


def direct_run(directory):
    # Exercise translation, link and direct launch on the case's chart.
    source = directory / "strategy.pine"
    source.write_text('//@version=6\nstrategy("0")\nplot(close)\n', encoding="ascii")
    input_file(source)
    env = dict(os.environ, PINEFORGE_PREFIX=str(prefix), PINEFORGE_IN_DIR=str(directory),
               PINEFORGE_INPUT_TF="1", PINEFORGE_SCRIPT_TF="1")
    def run(side, command, settings):
        side.mkdir()
        scratch = side / "scratch"
        scratch.mkdir()
        result = subprocess.run(command, cwd=side, env=dict(settings, TMPDIR=str(scratch)), capture_output=True)
        (side / "stdout.json").write_bytes(result.stdout)
        (side / "stderr.txt").write_bytes(result.stderr)
        return result.returncode

    left, right = directory / "direct-base", directory / "direct-head"
    clock = directory / "clock"
    before = run(left, ["bash", baseline], dict(env, PF_REFERENCE_SCRIPT=str(legacy),
                 PF_REFERENCE_CLOCK=str(clock), PYTHONPATH=str(output) + os.pathsep + env["PYTHONPATH"]))
    readings = input_file(clock).read_text().splitlines()
    require(len(readings) == 2, "wall clock reads", len(readings), 2)
    after = run(right, [*trace_command(directory), entry], dict(env, PF_BATCH_CLOCK=" ".join(readings)))
    print("direct reference exit", before, "candidate exit", after)
    check_producer(directory)
    require(before == after == 0, "direct exits", (before, after), (0, 0))
    compare_files(left, right, {Path("stdout.json")})
    report = json.loads((right / "stdout.json").read_bytes())
    require("summary" in report, "direct report", list(report), "summary")


def prepare(case, directory):
    # Use the same case families, compiled modules and data builders as
    # test_native_run_bytes.proof_case. Only the release policies vary below.
    chart = directory / "ohlcv.csv"
    group, index = case[0], int(case[1:]) - 1
    resident = group != min(ids)[0]
    special = not resident and index == len(golden.SCENARIOS)
    packed = not resident and index == len(golden.SCENARIOS) + 1
    module = modules[int(special)]
    args = ["--so", str(module), "--input-tf", "1", "--script-tf", "1"]
    info = {}
    if special:
        with chart.open("w", newline="", encoding="ascii") as stream:
            writer = csv.writer(stream)
            writer.writerow(("timestamp", "open", "high", "low", "close", "volume"))
            for i, value in enumerate(engine.PROFIT_PRICES):
                writer.writerow((engine.START + i * engine.STEP, value, value, value, value, 10))
        info.update(mintick=1, pointvalue=1, timezone="UTC", session="24x7")
        args += ["--bar-magnifier", "false", "--inputs", json.dumps({"trade": "true"}),
                 "--overrides", json.dumps({"initial_capital": 12345})]
    else:
        if resident:
            shape = ("fifo", "two_groups", "zero")[index]
            rq.csv_tape(chart, shape)
            if shape == "zero":
                args += ["--overrides", json.dumps({"initial_capital": "16384"})]
        else:
            shape = golden.SCENARIOS[0 if packed else index]
            chart.write_text(golden.chart_text(shape), encoding="ascii")
        args += ["--inputs", json.dumps({"shape": shape}), "--run-id",
                 proof.option_literal(rq.invoke if resident else golden.worker, "--run-id")]
    input_file(chart)
    data = ["--ohlcv", str(chart)]
    if packed:
        input_file(root / "docker/pf_bars.py")
        import pf_bars
        path = chart.with_suffix(".bin")
        pf_bars.convert_csv(chart, path, symbol=proof.conversion_label(), tf="1")
        data = ["--ohlcv-bin", str(input_file(path))]
        input_file(Path(str(path) + ".json"))
    metadata = directory / "metadata.json"
    metadata.write_bytes(rq.wire({"syminfo": info}))
    if special:
        args += ["--syminfo", str(input_file(metadata))]
    strict = directory / "strict.json"
    info["_pineforge_runner_syminfo"] = {"type": "synthetic", "strings": {"country": "00"}}
    strict.write_bytes(rq.wire({"syminfo": info}))
    strict_args = args.copy()
    if special:
        strict_args[strict_args.index("--syminfo") + 1] = str(input_file(strict))
    else:
        strict_args += ["--syminfo", str(input_file(strict))]

    with chart.open() as source:
        times = [int(row["timestamp"]) for row in csv.DictReader(source)]
    require(bool(times), "chart length", len(times), "positive")
    inventory = directory / "inventory.json"
    inventory.write_bytes(rq.wire({
        "schema": "pineforge-request-feed-inventory/v1", "source_sha256": "0" * 64,
        "artifact_sha256": proof.signature(module)[1], "primary_chart_timeframe": "1", "entries": [],
    }))
    window = ["--ohlcv", str(chart), "--report-policy", "selected-window/v1",
              "--window-start-ms", str(times[0]), "--window-end-ms", str(times[-1] + 3 * rq.MINUTE),
              "--fed-start-ms", str(times[0]), "--preroll-bars", "0",
              "--request-feed-inventory", str(input_file(inventory))]
    direct_run(directory)
    return {
        "full": (args + data, {}),
        "benchmark": (args + data + ["--bench", "--warmup", "1", "--repeats", "2"], {}),
        "inherited": (args + data, {"inherited": True}),
        "selected": (args + window, {}),
        "jailed": (args + data, {"jailed": True}),
        "supervised": (args + data, {"supervised": True, "inherited": True}),
        "strict": (strict_args + data, {"strict": "1"}),
    }


def published(script, work, args, options):
    # The signed cases supply precompiled modules. Publish each side's real
    # command in this mode; bind the prepared inputs at the engine boundary.
    # The test host supplies live descriptors only at execution (build-only
    # forbids supervisor controls).
    work.mkdir()
    inputs = work.parent.parent
    env = dict(os.environ, PINEFORGE_PREFIX=str(prefix), PINEFORGE_IN_DIR=str(inputs),
               PINEFORGE_BUILD_ONLY="1", PINEFORGE_WORK_DIR=str(work))
    for flag in ("--inputs", "--overrides", "--input-tf", "--script-tf", "--bar-magnifier",
                 "--run-id", "--syminfo", "--warmup", "--repeats", "--report-policy",
                 "--window-start-ms", "--window-end-ms", "--preroll-bars", "--fed-start-ms"):
        if flag in args:
            env["PINEFORGE_" + flag[2:].replace("-", "_").upper()] = args[args.index(flag) + 1]
    if "--bench" in args:
        env["PINEFORGE_BENCH"] = "1"
    if options.get("jailed"):
        env["PINEFORGE_RUN_JSON_PROFILE"] = "jailed"
    if options.get("strict"):
        env["PINEFORGE_STRICT_METADATA"] = options["strict"]
    if options.get("inherited"):
        env["PINEFORGE_REPORT_SINK_FD"] = "7"
    result = subprocess.run(["bash", script], cwd=inputs, env=env, capture_output=True)
    require((result.returncode, result.stdout) == (0, b""), "build-only status and stdout",
            (result.returncode, result.stderr), (0, b""))
    manifest = json.loads(input_file(work / "engine-step.json").read_bytes())
    argv = manifest["argv"]
    command, tail = argv[:argv.index("--so")], argv[argv.index("--so"):]
    if script == entry:
        require(command == [str(binary)], "installed command", command, [str(binary)])
    else:
        require(len(command) == 2 and command[1] == str(legacy) and Path(command[0]).samefile(sys.executable),
                "reference command", command, [sys.executable, str(legacy)])
    require(tail[:4] == ["--so", str(work / "strategy.so"), "--ohlcv", str(inputs / "ohlcv.csv")],
            "published module and chart", tail[:4], (work, inputs))
    tail[1] = args[args.index("--so") + 1]
    if "--ohlcv-bin" in args:
        tail[2:4] = ["--ohlcv-bin", args[args.index("--ohlcv-bin") + 1]]
    # No generated source belongs to a precompiled fixture module.
    pos = tail.index("--generated-cpp")
    source = ["--generated-cpp", str(work / "strategy.cpp"), "--transpiled", "true"]
    require(tail[pos:pos+4] == source, "source slots", tail[pos:pos+4], source)
    del tail[pos:pos+4]
    if "--report-policy" in args:
        pos = tail.index("--request-feed-inventory") + 1
        bound = str(input_file(work / "request_feed_inventory.json"))
        require(tail[pos] == bound, "bound inventory", tail[pos], bound)
        tail[pos] = args[args.index("--request-feed-inventory") + 1]
    if options.get("inherited"):
        pos = tail.index("--report-sink-fd")
        require(tail[pos+1] == "7", "inherited descriptor", tail[pos+1], "7")
        del tail[pos:pos+2]  # capture_release supplies the open socket.
    return command, tail


# The driver's diagnostic capture links the first private sink before
# cleanup. The byte harness already does this except for benchmark trials.
benchmark_reference = r"""
import os
from pathlib import Path
import sys
import tempfile
sys.path.insert(0, sys.argv.pop(1))
import test_native_run_bytes as proof
create = tempfile.mkstemp
target = Path(os.environ["TMPDIR"]).parent / "primary.ndjson"
def preserve(*args, **kwargs):
    fd, path = create(*args, **kwargs)
    if kwargs.get("suffix") == ".sink" and not target.exists():
        os.link(path, target)
    return fd, path
tempfile.mkstemp = preserve
sys.exit(proof.reference(sys.argv[1:]))
"""


def emitted(directory):
    names = set()
    for path in directory.rglob("*"):
        checked(path)
        require(not path.is_symlink(), "output type", "link", "regular file or directory")
        if not path.is_dir():
            require(path.is_file(), "output type", "irregular", "file")
            names.add(path.relative_to(directory))
    return names


def compare_files(left, right, required):
    a, b = emitted(left), emitted(right)
    require(a == b and required <= a, "output names and requirements", (sorted(a), sorted(b)), sorted(required))
    for name in sorted(a | b):
        before, after = left / name, right / name
        one, two = proof.signature(before), proof.signature(after)
        print(name, "reference (bytes,sha256)", one, "native (bytes,sha256)", two)
        if name in required:
            require(one[0] and two[0], f"required {name} bytes", one[0], two[0])
        result = subprocess.run(["cmp", "--", before, after])
        print(name, "cmp to EOF", result.returncode)
        if one != two or result.returncode:
            proof.first_difference(before, after)
            raise RuntimeError(f"FAIL {name} {one} / {two}, cmp={result.returncode}")


def terminal(packet, directory):
    # The TEST host has no domain measurement. Check the separate child and
    # finalizer statuses and the socket's receipts against the bytes received.
    status = (packet.get("contract"), packet.get("exit_class"), packet.get("exit_status"),
              packet.get("complete"), packet.get("failure"))
    expected = ("supervised/v1", "resource_refusal", 1, False, None)
    require(status == expected, "terminal status", status, expected)
    producer, sink = packet["producer"], packet["sink_verification"]
    actual = (producer["exit_status"], producer["signal"], sink["exit_status"], sink["complete"])
    print("producer status, signal, finalizer status, complete:", actual)
    require(actual == (0, None, 0, True), "supervised writers", actual, (0, None, 0, True))
    for channel, name in (("report", "stdout.json"), ("candidate", "stdout.json"), ("sink", "sink.ndjson")):
        record = packet["channels"][channel]
        actual = (record["complete"], record["written_bytes"], record["sha256"])
        expected = (True, *proof.signature(directory / name))
        require(actual == expected, channel, actual, expected)


def validate(directory, mode, args, options, packet):
    raw = (directory / "stdout.json").read_bytes()
    require(raw.endswith(b"\n") and raw.count(b"\n") == 1, "report lines", raw.count(b"\n"), 1)
    report = json.loads(raw)
    require("summary" in report and "error" not in report, "report", list(report), "success")
    diagnostics = report["diagnostics"]
    if mode == "benchmark":
        require(diagnostics["timing"]["repeats"] == 2, "samples", diagnostics["timing"]["repeats"], 2)
    if mode == "selected":
        require("report_window" in report and "phase_timing" in diagnostics, "window",
                (list(report), list(diagnostics)), "report_window and phase_timing")
    if mode == "strict":
        message = b"pineforge: runner syminfo protocol=1"
        require(message in (directory / "stderr.txt").read_bytes().splitlines(),
                "strict metadata", "reader absent", "reader present")
    if mode == "jailed":
        arena = (diagnostics["scratch_arena_jailed"], diagnostics["scratch_arena_bytes"])
        require(arena == (True, 16 << 20), "arena", arena, (True, 16 << 20))
    if options.get("inherited"):
        import pf_sink
        extra = {"report_sink", "trades", "equity_curve"}.intersection(report)
        require(not extra, "descriptor projection", extra, set())
        with pf_sink.SinkReader(directory / "sink.ndjson") as reader:
            for _ in reader:
                pass
            require(reader.complete, "sink receipt", reader.complete, True)
    if mode == "supervised":
        terminal(packet, directory)
    trace = (directory / ("stderr.txt" if mode == "supervised" else "handoff.txt")).read_text().splitlines()
    clocks = [line for line in trace if line.startswith("clock ")]
    expected = [f"clock {name} {value}" for name, value in proof.script_for(args)]
    require(clocks == expected, "clock alignment", clocks, expected)
    count = sum(bool(re.fullmatch(r"chart total [1-9][0-9]* [a-f0-9]{64}", line)) for line in trace)
    expected = 4 if mode == "benchmark" else 1
    require(count == expected, "chart handoffs", count, expected)


def compare(directory, mode, request, options):
    directory.mkdir()
    original, args = published(baseline, directory / "base-build", request, options)
    command, native_args = published(entry, directory / "head-build", request, options)
    require(args == native_args, "engine arguments", args, native_args)
    left, right = directory / "reference", directory / "candidate"
    reference = [original[0], "-B", str(helper), "--reference"]
    if mode == "benchmark":
        reference = [original[0], "-B", "-c", benchmark_reference, str(helper.parent)]
    before, first = proof.capture_release(reference, args, left, reference_side=True, **options)
    after, second = proof.capture_release([*trace_command(directory), *command], native_args, right, **options)
    print("reference run_json.py exit", before, "candidate", command[0], "exit", after)
    check_producer(directory, mode == "supervised")
    expected = 1 if mode == "supervised" else 0
    require(before == after == expected, "exits", (before, after), (expected, expected))
    required = {Path("stdout.json"), Path("stderr.txt" if mode == "supervised" else "handoff.txt")}
    if options.get("inherited"):
        required.add(Path("sink.ndjson"))
    elif mode != "jailed":
        required.add(Path("primary.ndjson"))
    compare_files(left, right, required)
    validate(left, mode, args, options, first)
    validate(right, mode, args, options, second)


completed = 0
for number, case in enumerate(ids, 1):
    directory = output / str(number)
    directory.mkdir()
    print("case", number, "of", len(ids))
    modes = prepare(case, directory)
    require(len(modes) == 7, "modes", len(modes), 7)
    for mode, (args, options) in modes.items():
        print("case", number, mode)
        compare(directory / mode, mode, args, options)
        completed += 1
        print("PASS case", number, mode, "whole bytes and statuses")
require(completed == 7 * len(ids) and completed, "completed rows", completed, 7 * len(ids))
print("PASS release comparisons", completed)
PY
