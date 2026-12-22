"""Box differential check using signed case IDs and the repository's own input builders."""
import argparse
import ast
import contextlib
import csv
import ctypes
import fcntl
import hashlib
import importlib.metadata
import importlib.util
import itertools
import json
import os
from pathlib import Path
import re
import socket
import subprocess
import sys
import time
import threading
import types


ROOT = Path(__file__).resolve().parents[1]
REFERENCE = ROOT / "docker/run_json.py"
EDGES = ("1e-13", "-1e-13", "1e16", "-1e16")
DESTINATIONS = {"--report-sink": "primary.ndjson", "--report-replay-sink": "replay.ndjson"}
SIGNED = "564cc2c93b20c56ef3273d298d3a99e0800656af92eadf17a3ab3a4d5ead835d"
DENIED = (".ssh", ".aws", ".codex")


def require(condition, reason, left, right):
    if not condition:
        raise RuntimeError(f"NOT COMPARED {reason}: {left!r} / {right!r}")


def allowed(name, parent=ROOT):
    path = parent / name
    for candidate in (path, path.resolve()):
        components = candidate.parts
        blocked = (any(p in DENIED for p in components) or candidate.name.endswith(".env")
                   or "/.config/zsh/keys/" in str(candidate) + "/"
                   or "/.config/pineforge/" in str(candidate) + "/")
        require(not blocked, "input path", "restricted", "permitted")
    return path.absolute()


def announce(path):
    print("input", path, flush=True)
    require(path.is_file() and path.stat().st_size, "file", path, "nonempty regular file")


def signed_ids(path):
    digest = signature(path)[1]
    require(digest == SIGNED, "signed list digest", digest, SIGNED)
    ids = []
    for line in path.read_text(encoding="utf-8").splitlines():
        if re.match(r"^[PR]\d+ *\|", line):
            fields = line.split("|")
            require(len(fields) == 6, "case columns", len(fields), 6)
            ids.append(fields[0].strip())
    expected = [f"P{i}" for i in range(1, 6)] + [f"R{i}" for i in range(1, 4)]
    require(sorted(ids) == expected, "case IDs", ids, expected)
    return ids


def source_module(relative):
    path = allowed(relative)
    announce(path)
    spec = importlib.util.spec_from_file_location(path.stem, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def option_literal(fn, name):
    """Take the actual caller's constant argument without embedding its value here."""
    import inspect
    tree = ast.parse(inspect.getsource(fn))
    for node in ast.walk(tree):
        if isinstance(node, ast.List):
            for first, second in zip(node.elts, node.elts[1:]):
                if isinstance(first, ast.Constant) and first.value == name:
                    return ast.literal_eval(second)
    raise RuntimeError("NOT COMPARED missing option literal / " + name)


def conversion_label():
    path = allowed("tests/test_run_json_bin.py")
    announce(path)
    tree = ast.parse(path.read_text(encoding="utf-8"))
    function = next(fn for fn in tree.body if isinstance(fn, ast.FunctionDef)
                    and fn.name == "test_binary_chart_cli_is_a_chart_source")
    for call in ast.walk(function):
        if isinstance(call, ast.Call) and getattr(call.func, "attr", None) == "convert_csv":
            return next(ast.literal_eval(k.value) for k in call.keywords if k.arg == "symbol")
    raise RuntimeError("NOT COMPARED converter metadata / required")


def records(kind, bars, count, closes=None):
    data = ctypes.string_at(bars, count * 48) if count else b""
    for index in range(count):
        row = data[48*index:48*(index+1)]
        tail = "" if closes is None else f" {closes[index]}"
        yield f"{kind} bar {index} {hashlib.sha256(row).hexdigest()} {row.hex()}{tail}"
    yield f"{kind} total {count} {hashlib.sha256(data).hexdigest()}"


def script_for(args, edge=None):
    readings = []
    if "--bench" in args:
        repeats = max(1, int(args[args.index("--repeats")+1])) if "--repeats" in args else 20
        for i in range(repeats):
            readings.extend([("counter", str(1000*i+11)), ("counter", str(1000*i+71+i))])
    selected = "--report-policy" in args
    if selected:
        readings.extend([("phase", "10.0"), ("phase", "10.125")])
    readings.append(("wall", "0" if edge else "1.0"))
    if selected:
        readings.append(("phase", "10.3125"))
    readings.append(("wall", edge or "1.0"))
    if selected:
        readings.extend([("phase", "10.5625"), ("phase", "10.625")])
    return readings


def reference(args):
    """Install the host clock before import, leaving library and interpreter clocks alone."""
    fd = int(os.environ["PF_BATCH_DIAGNOSTIC_FD"])

    def emit(line):
        os.write(fd, (line + "\n").encode("ascii"))

    tokens = iter(os.environ.get("PF_BATCH_CLOCK", "").split())
    readings = list(zip(tokens, tokens))
    expected = iter(readings)
    proxy = types.ModuleType("time")
    proxy.__dict__.update(vars(time))

    def read(tag, real, convert):
        def clock():
            if sys._getframe(1).f_globals.get("__name__") not in ("run_json", "run_phase_transport"):
                return real()
            kind, value = next(expected)
            require(kind == tag, "clock tag", kind, tag)
            emit(f"clock {kind} {value}")
            return convert(value)
        return clock

    if readings:
        proxy.time = read("wall", time.time, float)
        proxy.perf_counter_ns = read("counter", time.perf_counter_ns, int)
        proxy.monotonic = read("phase", time.monotonic, float)
        sys.modules["time"] = proxy
    sys.path.insert(0, str(REFERENCE.parent))
    import run_json
    # Keep the same inode after normal temporary-file cleanup. No change
    # to the requested mode or either path seen by the engine.
    if fd != 2 and "--bench" not in args:
        import tempfile
        create = tempfile.mkstemp

        def observed_file(*args, **kwargs):
            handle, path = create(*args, **kwargs)
            name = {".sink": "primary.ndjson", ".jsonl": "replay.ndjson"}.get(kwargs.get("suffix"))
            if name and kwargs.get("prefix", "").startswith("pineforge-report-"):
                os.link(path, Path(os.environ["TMPDIR"]).parent / name)
            return handle, path

        tempfile.mkstemp = observed_file
    if "--report-policy" in args:
        planner = allowed(os.environ["PINEFORGE_REPLAY_RQ_PLANNER"])
        run_json.trusted_planner_path = lambda: str(planner)
    load = run_json.load_strategy

    def observed(path):
        lib = load(path)
        for name in ("run_backtest_full", "strategy_set_symbol_feed", "strategy_set_symbol_feed_borrowed_v1"):
            if not hasattr(lib, name):
                continue
            function = getattr(lib, name)

            def capture(*values, call=function, chart=name == "run_backtest_full"):
                if chart:
                    bars, count = values[1:3]
                    closes = None
                else:
                    bars, closes, count = values[3:6]
                for line in records("chart" if chart else "feed", bars, count, closes):
                    emit(line)
                return call(*values)
            setattr(lib, name, capture)
        if os.environ.get("PF_BATCH_TEST_ARRAY") == "1":
            from replay_rq_support import ArrayLibrary
            return ArrayLibrary(lib)
        return lib

    require(ctypes.sizeof(run_json.BarC) == 48, "bar layout", ctypes.sizeof(run_json.BarC), 48)
    run_json.load_strategy = observed
    sys.argv = [str(REFERENCE), *args]
    status = run_json.main(args) if os.environ.get("PF_BATCH_TEST_ARRAY") == "1" else run_json._host_main()
    if next(expected, None) is not None:
        raise RuntimeError("FAIL unused Python clock readings")
    return status


def signature(path):
    if not path.is_file():
        return (None, None)
    digest = hashlib.sha256()
    with path.open("rb") as f:
        for block in iter(lambda: f.read(1024 * 1024), b""):
            digest.update(block)
    return path.stat().st_size, digest.hexdigest()


def compare(left, right, *, empty_ok=False):
    a, b = signature(left), signature(right)
    print(left.name, "reference", a, "candidate", b, flush=True)
    if not (empty_ok and a[0] == b[0] == 0):
        require(a[0] and b[0], "artifact absent or empty", a, b)
    result = subprocess.run(["cmp", "--", left, right], check=False)
    if a != b or result.returncode:
        first_difference(left, right)
        raise RuntimeError(f"FAIL {left.name}: {a} / {b}, cmp={result.returncode}")


def first_difference(left, right):
    a = left.read_bytes().splitlines(keepends=True) if left.exists() else []
    b = right.read_bytes().splitlines(keepends=True) if right.exists() else []
    for index, (x, y) in enumerate(itertools.zip_longest(a, b), 1):
        if x != y:
            print("first differing line", left.name, index, "reference", x, "native", y, flush=True)
            return
    print("first differing line", left.name, "none; line counts", len(a), len(b), flush=True)


@contextlib.contextmanager
def phase_channel(args):
    if "--report-policy" not in args:
        yield [], (), None
        return
    reader, writer = socket.socketpair()
    with reader, writer:
        def receive():
            writer.close()
            with reader.makefile("rb") as stream:
                return stream.read()
        yield ["--run-phase-fd", str(writer.fileno())], (writer.fileno(),), receive


def launch(command, args, directory, readings, *, resident=False, loader=False, cwd=None, bindings=False):
    directory.mkdir(parents=True, exist_ok=True)
    scratch = directory / "scratch"
    scratch.mkdir()
    env = dict(os.environ, TMPDIR=str(scratch), PINEFORGE_RUN_JSON_PROFILE="unjailed")
    for name in ("PF_BATCH_CLOCK", "PF_BATCH_TEST_ARRAY", "PF_BATCH_TEST_LOAD",
                 "PF_SCRATCH_ARENA_FD", "PF_SCRATCH_ARENA_BYTES"):
        env.pop(name, None)
    if resident:
        env["PF_BATCH_TEST_ARRAY"] = "1"
    if loader:
        env["PF_BATCH_TEST_LOAD"] = "1"
    if bindings:
        env.update(LD_DEBUG="bindings", LD_DEBUG_OUTPUT=str(directory / "bindings"))
    if readings:
        env["PF_BATCH_CLOCK"] = " ".join(f"{k} {v}" for k, v in readings)
    try:
        env["PINEFORGE_CODEGEN_VERSION"] = importlib.metadata.version("pineforge-codegen")
    except importlib.metadata.PackageNotFoundError:
        env["PINEFORGE_CODEGEN_VERSION"] = "unknown"
    with (directory / "handoff.txt").open("xb") as trace, (directory / "stderr.txt").open("xb") as err, \
            (directory / "stdout.json").open("xb") as out:
        env["PF_BATCH_DIAGNOSTIC_FD"] = str(trace.fileno())
        with phase_channel(args) as phase:
            extra, fds, receive = phase
            status = subprocess.run([*command, *args, *extra], stdout=out, stderr=err, cwd=cwd or directory,
                                    env=env, pass_fds=(trace.fileno(), *fds), check=False).returncode
            if receive:
                (directory / "phases.jsonl").write_bytes(receive())
        return status


def elapsed(path):
    with path.open("rb") as stream:
        for line in stream:
            match = re.search(rb',"elapsed_seconds":(-?[0-9.e+-]+),"summary":\{', line)
            if match:
                return match.group(1)
    raise RuntimeError("NOT COMPARED elapsed_seconds: absent / required")


def prove_clock(command, args, fed, dest):
    status = launch(command, args, dest, None)
    require(status == 0, "real clock execution", status, 0)
    before = (fed / "stdout.json").read_bytes()
    after = (dest / "stdout.json").read_bytes()
    first = elapsed(fed / "stdout.json")
    second = elapsed(dest / "stdout.json")
    marker = b',"elapsed_seconds":'
    offset = before.index(marker + first + b',"summary":') + len(marker)
    if first == second or before[:offset] != after[:offset] or before[offset+len(first):] != after[offset+len(second):]:
        raise RuntimeError(f"FAIL real clock versus scripted clock: {first!r} / {second!r}")
    print("real-clock control: only elapsed_seconds differs", first, second, flush=True)
    for flag, filename in DESTINATIONS.items():
        if flag in args:
            compare(fed / filename, dest / filename)


def pair(binary, args, dest, *, edge=None, control=False, resident=False, source=None,
         root_cwd=False, bindings=False):
    python, native = dest / "python", dest / "native"
    clock = script_for(args, edge)
    ref = [sys.executable, "-B", str(Path(__file__).resolve()), "--reference"]
    outputs = [name for flag, name in DESTINATIONS.items() if flag in args]
    if "--report-policy" in args:
        outputs.append("phases.jsonl")

    def run(command, side):
        if source is not None:
            side.mkdir(parents=True)
            (side / source.name).symlink_to(source)
            if source.suffix == ".bin":
                (side / (source.name + ".json")).symlink_to(str(source) + ".json")
        status = launch(command, args, side, clock, resident=resident, cwd=ROOT if root_cwd else None,
                        bindings=bindings)
        if root_cwd:
            for flag, name in DESTINATIONS.items():
                if flag in args:
                    path = allowed(args[args.index(flag)+1])
                    if path.is_file():
                        path.rename(side / name)
        return status

    left = run(ref, python)
    right = run([binary], native)
    print("exit reference", left, "native", right, flush=True)
    if bindings:
        for side in (python, native):
            for path in side.glob("bindings.*"):
                announce(path)
                with path.open(errors="replace") as log:
                    for line in log:
                        if "replay_strategy.so" in line and any(name in line for name in (
                                "strategy_native_run_v1", "strategy_configure_native_ext_v1",
                                "strategy_native_host_create_v1", "strategy_set_report_replay_v1")):
                            print(side.name, line.strip(), flush=True)
    missing = [name for name in ("stdout.json", *outputs)
               if not all((side / name).is_file() and (side / name).stat().st_size for side in (python, native))]
    if left or right or missing:
        for name in dict.fromkeys(["stdout.json", "stderr.txt", *missing]):
            first_difference(python / name, native / name)
        raise RuntimeError(f"FAIL exits {left} / {right}; NOT COMPARED missing files {missing} / {outputs}")
    compare(python / "handoff.txt", native / "handoff.txt")
    for side in (python, native):
        trace = (side / "handoff.txt").read_text().splitlines()
        print(side.name, *[line for line in trace if " total " in line], flush=True)
        observed = [r for r in trace if r.startswith("clock ")]
        expected = [f"clock {kind} {v}" for kind, v in clock]
        require(observed == expected, "clock alignment", observed, expected)
        charts = [r for r in trace if re.fullmatch(r"chart total [1-9][0-9]* [a-f0-9]{64}", r)]
        repeats = 1
        if "--bench" in args:
            warmup = max(0, int(args[args.index("--warmup")+1])) if "--warmup" in args else 3
            repeats += warmup + (len(clock)-2)//2
        require(len(charts) == repeats, "chart handoffs", len(charts), repeats)
        with (side / "stdout.json").open("rb") as f:
            first = f.readline()
            require(first.endswith(b"\n") and not f.read(1), "single JSON line", len(first), "one LF")
            require(first.startswith(b'{"engine":"pineforge","input":'), "success report", first[:32], "input")
    if edge is not None:
        print("printer", edge, "reference", elapsed(python / "stdout.json"),
              "native", elapsed(native / "stdout.json"), flush=True)
    compare(python / "stdout.json", native / "stdout.json")
    # The old executable deletes its automatic files. Do not turn that
    # lifecycle into a false red: the regression is the run/report itself.
    if "--report-replay" in args and "--red-replay" not in sys.argv:
        if not resident and "--report-sink" not in args:
            outputs.append("primary.ndjson")
        if "--report-replay-sink" not in args:
            outputs.append("replay.ndjson")
    for filename in outputs:
        compare(python / filename, native / filename)
    if control:
        for command, fed in ((ref,python), ([binary],native)):
            actual = dest / (fed.name + "-real")
            if source:
                actual.mkdir()
                (actual / source.name).symlink_to(source)
            prove_clock(command, args, fed, actual)
    print("PASS paired bytes", flush=True)


def compare_load(binary, library, source, dest, *, feed_index=None):
    import run_json
    announce(source)
    packed = source.suffix == ".bin"
    args = ["--so", str(library), "--ohlcv-bin" if packed else "--ohlcv", str(source)]
    expected = []
    if feed_index:
        announce(feed_index)
        args += ["--symbol-feeds", str(feed_index)]
        instruments = run_json.load_symbol_feeds(feed_index)
        try:
            for instrument in instruments:
                for feed in instrument["feeds"]:
                    expected.extend(records("feed", feed["bars"], feed["n"], feed["close_ms"]))
        finally:
            run_json.close_symbol_feeds(instruments)
    if packed:
        announce(allowed(str(source) + ".json"))
        with run_json.load_bars_bin(source) as mapped:
            expected.extend(records("chart", mapped["bars"], mapped["n"]))
    else:
        bars, n, _ = run_json.load_bars(source)
        expected.extend(records("chart", bars, n))
    status = launch([binary], args, dest, None, loader=True)
    actual = (dest / "handoff.txt").read_text().splitlines()
    require(status == 0, "loader exit reference/native", 0, status)
    require((dest / "stdout.json").stat().st_size == 0, "loader stdout",
            (dest / "stdout.json").stat().st_size, 0)
    for index, (left, right) in enumerate(itertools.zip_longest(expected, actual)):
        if left != right:
            print("FAIL first differing bar", index, "Python record", left, "native record", right, flush=True)
            raise RuntimeError(f"FAIL bar comparison: {source.name} at line {index+1}")
    print("PASS loader", source.name, *[r for r in actual if " total " in r], flush=True)
    return expected


class ConversionFailed(Exception):
    pass


def both_forms(binary, module, chart, dest, label, *, feeds=None):
    import pf_bars
    path = chart.with_suffix(".bin")
    csv_rows = compare_load(binary, module, chart, dest / "csv", feed_index=feeds)
    try:
        pf_bars.convert_csv(chart, path, symbol=label, tf="1")
    except Exception as error:
        raise ConversionFailed(str(error)) from error
    print("binary", path.name, "sha256", signature(path)[1], flush=True)
    bin_rows = compare_load(binary, module, path, dest / "binary", feed_index=feeds)
    for i, (left, right) in enumerate(itertools.zip_longest(csv_rows, bin_rows)):
        if left != right:
            raise RuntimeError(f"FAIL first differing bar {i}: CSV {left} / binary {right}")
    return path


def synthetic(binary, module, out, label):
    import pf_bars
    header = "timestamp,open,high,low,close,volume"
    variants = [
        (header, '\n', '"60000","1","2","0.5","1.5","3"', True),
        (header, '\r\n', '60000,+1.,2,.5,15e-1,3', True),
        (header, '\r', '60000,1,2,.5,1.5,3', True),
        (header, '\n', '60000,1,2,.5,1.5,3', False),
        ('"volume",close,low,high,open,timestamp,extra', '\n', '3,1.5,.5,2,1,60000,"a,b"', True),
        (header + ',volume', '\n', '60000,1,2,.5,1.5,7,3', True),
        (header, '\n', '60000,1,2,.5,1.5,-1e-999', True),
    ]
    for volume in ("0", "-0", "nan", "-nan", "NaN"):
        variants.append((header, "\n", "60000,1,2,0.5,1.5," + volume, True))
    for index, (columns, newline, row, final) in enumerate(variants):
        dest = out / str(index)
        dest.mkdir(parents=True)
        chart = dest / "edge.csv"
        chart.write_bytes((columns + newline + row + (newline if final else "")).encode("ascii"))
        both_forms(binary, module, chart, dest, label)
    # Optional volume, BOM and explicit close times apply only to auxiliary CSV.
    chart = out / "simple.csv"
    chart.write_text(header + "\n60000,1,2,.5,1.5,3\n", encoding="ascii")
    tables = {}
    for i, (suffix, value) in enumerate((("", ""), (",volume", ","), (",volume", ",-nan"))):
        feed = out / f"aux{i}.csv"
        feed.write_text("timestamp,open,high,low,close,time_close" + suffix +
                        "\n60000,1,2,.5,1.5,120000" + value + "\n", encoding="utf-8-sig")
        announce(feed)
        packed = feed.with_suffix(".bin")
        pf_bars.convert_csv(feed, packed, symbol=label, tf="1", feed=True)
        for file in (packed, packed.with_suffix(".close.bin"), Path(str(packed)+".json")):
            announce(file)
        tables[str(i)] = {"feeds": {"1": feed.name, "2": packed.name}}
    index = out / "feeds.json"
    index.write_text(json.dumps({"symbols": tables}), encoding="ascii")
    both_forms(binary, module, chart, out / "auxiliary", label, feeds=index)


def proof_case(case, dest, binary, label, sources):
    golden, rq, engine = sources
    dest.mkdir(parents=True)
    second = case == "P4"
    resident = case.startswith("R")
    module = allowed(os.environ["PINEFORGE_REPLAY_LIBRARY" if second else "PINEFORGE_REPLAY_RQ_LIBRARY"])
    announce(module)
    chart = dest / ("bars.csv" if second else "chart.csv")
    if second:
        with chart.open("w", newline="", encoding="ascii") as stream:
            writer = csv.writer(stream)
            writer.writerow(("timestamp", "open", "high", "low", "close", "volume"))
            for i, price in enumerate(engine.PROFIT_PRICES):
                writer.writerow((engine.START + i*engine.STEP, price, price, price, price, 10))
        info = dest / "syminfo.json"
        info.write_text(json.dumps({"syminfo": {"mintick": 1, "pointvalue": 1,
                                                 "timezone": "UTC", "session": "24x7"}}), encoding="ascii")
        announce(info)
    elif resident:
        shape = {"R1": "fifo", "R2": "two_groups", "R3": "zero"}[case]
        count = rq.csv_tape(chart, shape)
    else:
        shape = golden.SCENARIOS[0 if case == "P5" else int(case[1:])-1]
        chart.write_text(golden.chart_text(shape), encoding="ascii")
    packed = both_forms(binary, module, chart, dest / "load", label)
    source = None if second or resident else (packed if case == "P5" else chart)
    args = ["--so", str(module), "--ohlcv-bin" if case == "P5" else "--ohlcv",
            source.name if source else str(chart), "--input-tf", "1", "--script-tf", "1"]
    if second:
        args += ["--bar-magnifier", "false", "--syminfo", str(info),
                 "--inputs", json.dumps({"trade": "true"}),
                 "--overrides", json.dumps({"initial_capital": 12345}), "--report-replay"]
    else:
        args += ["--inputs", json.dumps({"shape": shape}), "--run-id",
                 option_literal(rq.invoke if resident else golden.worker, "--run-id")]
        if not resident:
            args += ["--profile", "unjailed"]
    if resident:
        args.append("--report-replay")
        if case != "R1":
            args += ["--report-replay-sink", DESTINATIONS["--report-replay-sink"]]
        if case == "R3":
            inventory = dest / "inventory.json"
            inventory.write_bytes(rq.wire({
                "schema": "pineforge-request-feed-inventory/v1", "source_sha256": "0"*64,
                "artifact_sha256": signature(module)[1], "primary_chart_timeframe": "1", "entries": [],
            }))
            announce(inventory)
            args += ["--report-policy", "selected-window/v1", "--window-start-ms", str(rq.START),
                     "--window-end-ms", str(rq.START + (count+2)*rq.MINUTE), "--preroll-bars", "0",
                     "--fed-start-ms", str(rq.START), "--request-feed-inventory", str(inventory),
                     "--overrides", json.dumps({"initial_capital": "16384"})]
    print(case, "full", flush=True)
    pair(binary, args, dest / "full", source=source, root_cwd=second, resident=resident, control=case == "P1")
    if not resident:
        print(case, "sink", flush=True)
        sink_args = args.copy()
        for flag, filename in DESTINATIONS.items():
            if flag == "--report-sink" or second:
                # A named primary with replay requires a companion on both hosts.
                sink_args += [flag, str(dest / filename) if second else filename]
        pair(binary, sink_args, dest / "sink", source=source, root_cwd=second)
    return args, source


def borrowed(stack, fd):
    """Leave the low numbers available to the child's fixed arena slot."""
    copy = fcntl.fcntl(fd, fcntl.F_DUPFD_CLOEXEC, 10)
    stack.callback(os.close, copy)
    return copy


@contextlib.contextmanager
def arena(size):
    """A distinct sealed Linux arena for each invocation, as in the fd tests."""
    try:
        previous = fcntl.fcntl(5, fcntl.F_DUPFD_CLOEXEC, 10)
    except OSError:
        previous = None
    fd = (os.memfd_create("scratch", 3) if hasattr(os, "memfd_create")
          else ctypes.CDLL(None, use_errno=True).memfd_create(b"scratch", 3))
    require(fd >= 0, "arena creation", fd, "open descriptor")
    try:
        os.ftruncate(fd, size)
        seals = 1 | 2 | 4
        fcntl.fcntl(fd, 1033, seals)
        actual = fcntl.fcntl(fd, 1034)
        require(actual == seals, "arena seals", actual, seals)
        if fd != 5:
            os.dup2(fd, 5, inheritable=False)
        yield 5
    finally:
        if previous is None:
            if fd != 5:
                os.close(5)
        else:
            os.dup2(previous, 5, inheritable=False)
            os.close(previous)
        os.close(fd)


def capture_release(command, args, dest, *, strict=None, inherited=False, jailed=False,
                    supervised=False, reference_side=False, negative=False):
    dest.mkdir(parents=True)
    scratch = dest / "scratch"
    scratch.mkdir()
    env = {k: v for k, v in os.environ.items()
           if not k.startswith(("PF_BATCH_", "PF_SCRATCH_", "PINEFORGE_REPORT_",
                                "PINEFORGE_CHANNEL_", "PINEFORGE_TERMINAL_", "PINEFORGE_DIAGNOSTIC_"))
           and k not in ("PINEFORGE_STRICT_METADATA", "PINEFORGE_COMMAND_SCRATCH_DIR")}
    env.update(TMPDIR=str(scratch), PINEFORGE_RUN_JSON_PROFILE="jailed" if jailed else "unjailed")
    if strict is not None:
        env["PINEFORGE_STRICT_METADATA"] = strict
    try:
        env["PINEFORGE_CODEGEN_VERSION"] = importlib.metadata.version("pineforge-codegen")
    except importlib.metadata.PackageNotFoundError:
        env["PINEFORGE_CODEGEN_VERSION"] = "unknown"
    if not negative:
        env["PF_BATCH_CLOCK"] = " ".join(f"{k} {v}" for k, v in script_for(args))
    sink_bytes = bytearray()
    controls, descriptors = [], []
    terminal = None
    with contextlib.ExitStack() as parents, contextlib.ExitStack() as child:
        if jailed:
            size = 16 * 1024 * 1024
            descriptors.append(child.enter_context(arena(size)))
            env.update(PF_SCRATCH_ARENA_FD="5", PF_SCRATCH_ARENA_BYTES=str(size),
                       PF_SCRATCH_WINDOW_BYTES=str(1024 * 1024))
        if inherited:
            reader, endpoint = socket.socketpair()
            parents.enter_context(reader)
            fd = borrowed(child, endpoint.fileno())
            endpoint.close()
            descriptors.append(fd)
            controls.extend(["--report-sink-fd", str(fd)])

            def drain():
                while data := reader.recv(65536):
                    sink_bytes.extend(data)

            consumer = threading.Thread(target=drain)
            consumer.start()
        if supervised:
            # The supervisor forwards only its two private writers. Put proof
            # evidence on the producer diagnostic pipe, never on its candidate.
            env["PF_BATCH_DIAGNOSTIC_FD"] = "2"
            terminal, sender = socket.socketpair(socket.AF_UNIX, socket.SOCK_SEQPACKET)
            parents.enter_context(terminal)
            status_fd = borrowed(child, sender.fileno())
            sender.close()
            read_fd, write_fd = os.pipe()
            attestation = borrowed(child, read_fd)
            os.close(read_fd)
            attempt = os.urandom(16).hex()
            with os.fdopen(write_fd, "wb") as writer:
                writer.write(json.dumps({"schema": "pf-report-test-only-host-attestation",
                                         "version": 1, "attempt_id": attempt,
                                         "test_only_unisolated_process_fixture": True,
                                         "grants": {}}).encode() + b"\n")
            descriptors.extend([status_fd, attestation])
            controls.extend(["--report-channel", "supervised/v1",
                             "--terminal-status-fd", str(status_fd), "--attempt-id", attempt,
                             "--test-only-host-attestation-fd", str(attestation)])
            if reference_side:
                command = [sys.executable, "-B", str(REFERENCE.with_name("pineforge_report_supervise.py")),
                           *controls, "--", *command]
                controls = []
        else:
            trace = child.enter_context((dest / "handoff.txt").open("xb"))
            descriptors.append(trace.fileno())
            env["PF_BATCH_DIAGNOSTIC_FD"] = str(trace.fileno())
        result = subprocess.run([*command, *controls, *args], cwd=dest, env=env, capture_output=True,
                                pass_fds=tuple(descriptors), check=False)
        child.close()
        if inherited:
            consumer.join()
            (dest / "sink.ndjson").write_bytes(sink_bytes)
        (dest / "stdout.json").write_bytes(result.stdout)
        (dest / "stderr.txt").write_bytes(result.stderr)
        if supervised:
            packet = terminal.recv(65537)
            terminal = json.loads(packet) if packet else {}
            if terminal.get("attempt_id") != attempt:
                terminal = {}
    return result.returncode, terminal


def release_pair(binary, args, dest, *, error_code=None, **mode):
    print("release", dest.name, flush=True)
    ref = [sys.executable, "-B", str(Path(__file__).resolve()), "--reference"]
    python, native = dest / "python", dest / "native"
    supervised = mode.get("supervised", False)
    inherited = mode.get("inherited", False)
    negative = error_code is not None
    left, a = capture_release(ref, args, python, reference_side=True, negative=negative, **mode)
    right, b = capture_release([binary], args, native, negative=negative, **mode)
    print("exit reference", left, "native", right, flush=True)
    outputs = ["stdout.json"]
    if inherited:
        outputs.append("sink.ndjson")
    if not negative:
        outputs.append("stderr.txt" if supervised else "handoff.txt")
    missing = [name for name in outputs if not all(
        (side / name).is_file() and (side / name).stat().st_size for side in (python, native))]
    # The TEST adapter deliberately has no deployed domain measurement. Both
    # supervisors return 1, but both producers and finalizers must exit zero.
    wanted = 1 if negative or supervised else 0
    if left != right or left != wanted or missing:
        for name in dict.fromkeys(["stdout.json", "stderr.txt", *missing]):
            first_difference(python / name, native / name)
        raise RuntimeError(f"FAIL exits {left} / {right} expected {wanted}; NOT COMPARED {missing} / {outputs}")
    for name in outputs:
        compare(python / name, native / name)
    if "stderr.txt" not in outputs:
        compare(python / "stderr.txt", native / "stderr.txt", empty_ok=True)
    for side, packet in ((python, a), (native, b)):
        data = (side / "stdout.json").read_bytes()
        require(data.endswith(b"\n") and data.count(b"\n") == 1, "one report line", data.count(b"\n"), 1)
        report = json.loads(data)
        if negative:
            require(report.get("code") == error_code, "refusal code", report.get("code"), error_code)
            require(not (side / "handoff.txt").stat().st_size, "refusal handoffs",
                    (side / "handoff.txt").stat().st_size, 0)
            continue
        require("summary" in report and "error" not in report, "report", list(report), "success")
        trace = (side / ("stderr.txt" if supervised else "handoff.txt")).read_text().splitlines()
        expected = [f"clock {key} {value}" for key, value in script_for(args)]
        clocks = [line for line in trace if line.startswith("clock ")]
        require(clocks == expected, "clock alignment", clocks, expected)
        totals = [line for line in trace if line.startswith("chart total ")]
        require(bool(totals), "handoff", len(totals), "positive count")
        if mode.get("jailed"):
            diag = report["diagnostics"]
            require(diag["scratch_arena_jailed"] and diag["scratch_arena_bytes"] == 16 * 1024 * 1024,
                    "arena admission", diag["scratch_arena_bytes"], 16 * 1024 * 1024)
        if inherited:
            import pf_sink
            require(not {"report_sink", "trades", "equity_curve"}.intersection(report),
                    "fd projection", list(report), "summary without arrays or file reference")
            with pf_sink.SinkReader(side / "sink.ndjson") as reader:
                for _ in reader:
                    pass
                require(reader.complete, "sink receipt", reader.complete, True)
        if supervised:
            require(packet.get("contract") == "supervised/v1" and packet.get("failure") is None and
                    packet.get("exit_status") == 1 and packet.get("exit_class") == "resource_refusal" and
                    packet.get("complete") is False, "supervisor terminal", packet.get("failure"), None)
            producer = packet["producer"]
            require(producer["exit_status"] == 0 and producer["signal"] is None,
                    "producer exit", producer["exit_status"], 0)
            verification = packet["sink_verification"]
            require(verification["complete"] and verification["exit_status"] == 0,
                    "finalizer exit", verification["exit_status"], 0)
            for channel, name in (("report","stdout.json"), ("candidate","stdout.json"), ("sink","sink.ndjson")):
                observed = packet["channels"][channel]
                actual = signature(side / name)
                require(observed["complete"] and (observed["written_bytes"], observed["sha256"]) == actual,
                        channel, (observed["written_bytes"], observed["sha256"]), actual)
            print(side.name, "supervisor TEST facade 1; producer 0; verified sink; domain not measured")
    print("PASS release byte comparison", dest.name, flush=True)


def release_cases(binary, chart, out):
    out.mkdir()
    existing = allowed(os.environ["PF_BATCH_SINK_MODULE"])
    legacy = allowed(os.environ["PF_BATCH_LEGACY_MODULE"])
    for path in (existing, legacy, chart):
        announce(path)
    for directory in (REFERENCE.parent, binary.parent):
        for file in ("pineforge_report_supervise.py", "pineforge_report_deadlines.py",
                     "pineforge_sink_finalize.py", "pf_sink.py", "run_failure_codes.json"):
            announce(allowed(file, directory))
    args = ["--so", str(existing), "--ohlcv", str(chart), "--input-tf", "1", "--script-tf", "1"]
    old = ["--so", str(legacy), *args[2:]]
    info = out / "info.json"
    info.write_text(json.dumps({"syminfo": {"_pineforge_runner_syminfo": {
        "type": "synthetic", "strings": {"country": "00", "session_kind": "regular", "unused": None}}}}))
    bad = out / "malformed.json"
    bad.write_text('{"syminfo":')
    invalid = out / "invalid.json"
    invalid.write_text('{"syminfo":{"session_kind":42}}')
    for path in (info,bad,invalid):
        announce(path)
    release_pair(binary, [*args, "--syminfo", str(info)], out / "metadata-present", strict="1")
    release_pair(binary, args, out / "metadata-absent", strict="yes")
    release_pair(binary, [*args, "--syminfo", str(bad)], out / "metadata-malformed",
                 strict="true", error_code="syminfo_unreadable")
    release_pair(binary, [*args, "--syminfo", str(invalid)], out / "metadata-invalid",
                 strict="on", error_code="syminfo_unreadable")
    release_pair(binary, [*old, "--syminfo", str(info)], out / "metadata-setters-missing",
                 strict="1", error_code="strategy_library_incompatible")
    release_pair(binary, [*old, "--syminfo", str(info)], out / "metadata-off", strict="0")
    release_pair(binary, [*old, "--syminfo", str(info)], out / "metadata-case-sensitive", strict="TRUE")
    release_pair(binary, args, out / "inherited", inherited=True)
    release_pair(binary, args, out / "jailed", jailed=True)
    release_pair(binary, args, out / "jailed-inherited", jailed=True, inherited=True)
    release_pair(binary, args, out / "supervised", supervised=True, inherited=True)
    release_pair(binary, [*args, "--bench", "--warmup", "1", "--repeats", "2"], out / "benchmark")


def automatic_replay(binary, dest):
    """Exercise native host configuration and both automatic files together."""
    dest.mkdir(parents=True)
    module = allowed(os.environ["PINEFORGE_REPLAY_LIBRARY"])
    announce(module)
    bars = dest / "input.csv"
    prices = (80, 80, 86, 89, 99, 95, 111, 120)
    with bars.open("w", newline="", encoding="ascii") as stream:
        writer = csv.writer(stream)
        writer.writerow(("timestamp", "open", "high", "low", "close", "volume"))
        for i, p in enumerate(prices):
            writer.writerow((1704067200000 + i*60000, p, p, p, p, 10))
    info = dest / "metadata.json"
    info.write_text(json.dumps({"syminfo": {"mintick": 1, "pointvalue": 1,
                                             "timezone": "UTC", "session": "24x7"}}))
    announce(bars)
    announce(info)
    args = ["--so", str(module), "--ohlcv", str(bars), "--input-tf", "1", "--script-tf", "1",
            "--bar-magnifier", "false", "--syminfo", str(info), "--inputs", '{"trade":"true"}',
            "--overrides", '{"initial_capital":12345}', "--report-replay"]
    pair(binary, args, dest / "pair", root_cwd=True, bindings=True)


def scan_contract(scanner, dest):
    """Use the two reference readers as framing oracles, including the final LF."""
    import pf_sink
    import run_json
    announce(scanner)
    dest.mkdir(parents=True)
    primary, companion = dest / "primary", dest / "companion"
    run_json.write_report_sinks(primary_path=primary, replay_path=companion, run_id="",
                               initial_capital=100.0, pointvalue=1.0, net_profit_sum=0.0,
                               primary_records=[["E", 60000, 100.0, 0.0]])
    for path, reader, schema in ((primary, pf_sink.SinkReader, "pf-report-sink"),
                                 (companion, pf_sink.ReplaySinkReader, "pf-report-replay")):
        raw = path.read_bytes()
        body = raw[:raw.rindex(b"\n", 0, -1)+1]
        for kind, data in (("whole", raw), ("no-lf", raw[:-1]), ("no-trailer", body),
                           ("empty", b""), ("blank", b"\n"+raw), ("oversize", b" "*1048576+b"\n")):
            case = path.with_suffix("." + kind)
            case.write_bytes(data)
            print("input", case, flush=True)
            try:
                with reader(case) as rows:
                    list(rows)
                    accepted = rows.complete
            except (pf_sink.SinkFormatError, pf_sink.ReplaySinkFormatError):
                accepted = False
            require(accepted == (kind == "whole"), "reference framing", accepted, kind)
            native = subprocess.run([scanner, schema, case], capture_output=True, check=False)
            if native.returncode != (0 if accepted else 1):
                raise RuntimeError(f"FAIL scan {schema} {kind}: reference={accepted} "
                                   f"native={native.returncode} {native.stderr!r}")
            print("PASS scan", schema, kind, "accepted" if accepted else "refused", flush=True)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--binary", required=True, type=Path)
    parser.add_argument("--cases", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--edges", required=True)
    parser.add_argument("--bar-digests", action="store_true", required=True)
    parser.add_argument("--selected", action="store_true", required=True)
    parser.add_argument("--release-modes", action="store_true")
    parser.add_argument("--scanner", type=Path)
    parser.add_argument("--red-replay", action="store_true")
    opts = parser.parse_args()
    binary = allowed(opts.binary)
    if not binary.is_file():
        print("RED: pineforge-run is absent", flush=True)
        return 1
    announce(binary)
    announce(REFERENCE)
    cases = allowed(opts.cases)
    announce(cases)
    ids = signed_ids(cases)
    require(tuple(opts.edges.split(",")) == EDGES, "edge set", opts.edges, EDGES)
    out = allowed(opts.out)
    sys.path.insert(0, str(REFERENCE.parent))
    if opts.red_replay:
        try:
            automatic_replay(binary, out / "automatic")
        except RuntimeError:
            pair_dir = out / "automatic/pair"
            previous = json.loads((pair_dir / "native/stdout.json").read_bytes())
            baseline = json.loads((pair_dir / "python/stdout.json").read_bytes())
            if previous.get("error") != "incomplete report sink line" or "replay" not in baseline:
                raise
            print("RED automatic replay: incomplete report sink line", flush=True)
            return 1
        return 0
    for name in ("PINEFORGE_REPLAY_LIBRARY", "PINEFORGE_REPLAY_RQ_LIBRARY", "PINEFORGE_REPLAY_RQ_PLANNER"):
        announce(allowed(os.environ[name]))
    for path in ("docker/pf_bars.py", "docker/pf_sink.py", "docker/run_phase_transport.py",
                 "docker/selected_window_plan.py", "docker/selected_window_report.py",
                 "docker/request_feed_inventory.py", "docker/run_execution_observer.py"):
        announce(allowed(path))
    sys.path.insert(0, str(REFERENCE.parent))
    sources = (source_module("scripts/check_replay_off_golden.py"), source_module("docker/replay_rq_support.py"),
               source_module("tests/test_run_json_replay_engine.py"))
    label = conversion_label()
    failures = []
    if opts.scanner:
        scan_contract(allowed(opts.scanner), out / "scan")
        try:
            automatic_replay(binary, out / "automatic")
        except (RuntimeError, OSError, ValueError) as error:
            print("FAIL automatic replay", error, flush=True)
            failures.append("automatic")
    base = chart = None
    for case in ids:
        print("case", case, flush=True)
        try:
            request = proof_case(case, out / case, binary, label, sources)
        except ConversionFailed as error:
            print(case, "NOT RUN conversion error:", error, flush=True)
            failures.append(case)
            continue
        except Exception as error:
            print(case, "FAIL", type(error).__name__, error, flush=True)
            failures.append(case)
            continue
        print(case, "PASS", flush=True)
        if case == "P1":
            base, chart = request
    if failures:
        print("FAIL paired comparisons:", *failures, flush=True)
        return 1
    synthetic(binary, allowed(os.environ["PINEFORGE_REPLAY_RQ_LIBRARY"]), out / "loader-edges", label)
    for i, edge in enumerate(EDGES):
        pair(binary, base, out / f"edge-{i+1}", edge=edge, source=chart)
    if opts.release_modes:
        release_cases(binary, chart, out / "release")
    return 0


if __name__ == "__main__":
    if sys.argv[1:2] == ["--reference"]:
        raise SystemExit(reference(sys.argv[2:]))
    raise SystemExit(main())
