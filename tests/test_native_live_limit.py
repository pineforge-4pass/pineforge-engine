# SPDX-License-Identifier: Apache-2.0
"""One memory limit for a whole live run: counted before the start, kept for as long as it runs.

usage: test_native_live_limit.py CASE native|pine pineforge-live STRATEGY [OTHER_PROGRAM]

full_disk takes pineforge-live-test as its program.
By hand: resumed and without take a pineforge-live of another version as OTHER_PROGRAM,
numbers_million has a history of 1,000,000 bars, growth prints what a run without a limit gains
while it runs, and container needs docker. TMPDIR, or else the working directory, has to lie on a disk.
"""
import contextlib
import hashlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import signal
import sqlite3
import stat
import subprocess
import sys
import tempfile
import threading
import time

from kept_pages import compares_memory, on_one_processor
from test_batch_process_memory import STARTER, TELL_THE_CONTAINER, file_calls, whole_mib
from test_csv_read_memory import piped
from test_native_live_memory import (
    MIB, MINUTE, START, bar_input, clean, command, counted, history, peak, rows, turns)

PLAN = "--memory-plan"
LIMIT = "--process-memory-limit"
VARIABLE = "PINEFORGE_PROCESS_MEMORY_LIMIT_BYTES"
PARTS = ("program", "bars", "reading", "engine", "arena", "outputs", "report", "ledger", "input",
         "delivery", "web", "status", "spare")
# Bars of history and trades that are closed in them.
SHAPES = {"numbers": ((2_000, 2), (5_000, 2), (5_000, 1_000)),
          "numbers_large": ((10_000, 2), (100_000, 2), (300_000, 2),
                            (100_000, 1_000), (100_000, 10_000), (100_000, 50_000)),
          "numbers_million": ((1_000_000, 2),)}
# What a run without an end is fed with, and its options.
KINDS = {"bars": ("bars", ()), "ticks": ("ticks", ()),
         "budget": ("bars", ("--max-ledger-bytes", str(1 << 40))),
         "order_events": ("bars", ("--order-events",))}
# These columns hold the time of day.
CLOCK = {"events": {"created_at_ms"}, "delivery_state": {"oldest_ms"},
         "delivery_targets": {"last_attempt", "last_success"},
         "delivery_log": {"log_id", "started_at", "ended_at"}}
# What a run that was stopped has in common with one that never stopped. It can have one more
# checkpoint of its report, and an order can have needed one more request.
RECORD = ("inputs", "events", "event_routes", "report_snapshots", "report_integrity")
# No file of a run that is started by this can have more than 10 MiB.
SMALL_FILES = ("import os, resource, sys; resource.setrlimit(resource.RLIMIT_FSIZE, (10 << 20,) * 2); "
               "os.execv(sys.argv[1], sys.argv[1:])")
# What a script keeps in a container, how many inputs it gets behind 50 bars of history, and the
# seconds between two of them: a list that grows to a GiB, one that is written again at every input
# while it grows to half as much, one that is only written again from bar 30 on, later at inputs that
# come one by one, and one row that is larger than the container.
SCENES = {"adds": ({"TEST_KEEP_FROM": 50, "TEST_KEEP_BYTES": 26 * MIB}, 40, 0),
          "writes again": ({"TEST_KEEP_FROM": 50, "TEST_KEEP_BYTES": 12 * MIB, "TEST_WRITE_AGAIN": 1}, 40, 0),
          "writes again behind a quiet": ({"TEST_KEEP_FROM": 10, "TEST_KEEP_BYTES": 12 * MIB,
                                           "TEST_KEEP_UNTIL": 30, "TEST_WRITE_AGAIN": 1}, 5, 8),
          "one long row": ({"TEST_KEEP_FROM": 10, "TEST_KEEP_ROW": 256 * MIB}, 3, 0)}


def tick_input(bars, index):
    """Two ticks a minute after this many bars of history."""
    return json.dumps({"type": "tick", "ts": START + bars * MINUTE + index * MINUTE // 2,
                       "seq": index + 1, "price": 100 + index % 50, "qty": 1}) + "\n"


def inputs_after(bars, count):
    return [bar_input(bars + index) for index in range(count)]


def plan(line, settings=()):
    """The numbers of a run that does not start."""
    result = subprocess.run([*line, PLAN], stdin=subprocess.DEVNULL, capture_output=True,
                            env=clean(dict(settings)))
    assert result.returncode == 0, result.stderr.decode()
    (text,) = result.stdout.decode().splitlines()
    return json.loads(text)


def refusal(line, ledger, settings=()):
    """The sentence of a run that is refused before it makes its ledger."""
    result = subprocess.run(line, stdin=subprocess.DEVNULL, capture_output=True,
                            env=clean(dict(settings)))
    text = result.stderr.decode()
    assert result.returncode == 1 and not result.stdout, (result.returncode, result.stdout, text)
    assert not list(ledger.parent.glob(ledger.name + "*")), "a refused run made a ledger"
    return text


def watched(line, end):
    """The same run under a small starter, which writes its exit code and its peak to a file."""
    return [sys.executable, "-I", "-S", "-c", STARTER, end, *line]


def seen(end):
    code, used, _seconds = end.read_text(encoding="utf-8").split()
    return int(code), int(used)


def above(used, most, what):
    """Whether a run used more than it may. The answer is no where the system leaves the pages of
    files in the figure."""
    return compares_memory(f"{what}: {used} bytes, allowed {most}") and used > most


def finished(line, work, inputs, settings=()):
    """A run from its start to its end: the exit code, the digest of every line it wrote, its
    error text and the most memory it used."""
    feed, end = work / "feed", work / "end"
    feed.write_text("".join(inputs), encoding="ascii")
    with feed.open("rb") as source, tempfile.TemporaryFile() as output, \
            tempfile.TemporaryFile() as errors:
        with on_one_processor():
            subprocess.run(watched(line, end), stdin=source, stdout=output, stderr=errors,
                           env=clean(dict(settings)), check=True)
        output.seek(0)
        errors.seek(0)
        code, used = seen(end)
        return (code, [hashlib.sha256(text).hexdigest() for text in output],
                errors.read().decode(), used)


class Run:
    """A run that gets its inputs one after the other."""

    def __init__(self, line, settings=()):
        self.errors = tempfile.TemporaryFile()
        with on_one_processor():
            self.child = subprocess.Popen(line, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                          stderr=self.errors, env=clean(dict(settings)))

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.child.kill()
        self.child.wait()
        for file in (self.child.stdin, self.child.stdout, self.errors):
            with contextlib.suppress(BrokenPipeError):
                file.close()

    def give(self, text):
        """The line that follows the commit of this input. A run that has ended writes none."""
        with contextlib.suppress(BrokenPipeError):
            self.child.stdin.write(text.encode())
            self.child.stdin.flush()
        return self.child.stdout.readline()

    def end(self):
        with contextlib.suppress(BrokenPipeError):
            self.child.stdin.close()
        self.rest = self.child.stdout.read()
        code = self.child.wait()
        self.errors.seek(0)
        return code, self.errors.read().decode()


class Receiver(BaseHTTPRequestHandler):
    """Keeps the key and the text of every order, and accepts it as soon as it may answer."""

    protocol_version = "HTTP/1.1"
    taken, may_answer = [], threading.Event()

    def do_POST(self):
        text = self.rfile.read(int(self.headers["Content-Length"]))
        self.taken.append((self.headers["Idempotency-Key"], text))
        self.may_answer.wait(60)
        self.send_response(204)
        self.send_header("Content-Length", "0")
        self.end_headers()

    def log_message(self, *_):
        pass


@contextlib.contextmanager
def receiver():
    """The options of a run whose orders go to a receiver in this process."""
    Receiver.may_answer.set()
    with ThreadingHTTPServer(("127.0.0.1", 0), Receiver) as server:
        threading.Thread(target=server.serve_forever, daemon=True).start()
        try:
            yield ["--webhook-url", f"http://127.0.0.1:{server.server_port}/", "--allow-insecure-http"]
        finally:
            server.shutdown()


def orders():
    """Every order that arrived since the last call."""
    taken = sorted(Receiver.taken)
    Receiver.taken.clear()
    return taken


def reading(ledger):
    """Reads beside a run, and leaves the files of a run that broke off as they are."""
    return contextlib.closing(sqlite3.connect(f"file:{ledger}?mode=ro", uri=True, timeout=60))


def contents(ledger, tables=None, left_out=CLOCK):
    """The digest of every row, in any order. The bytes of a value count, not whether they lie
    there as a text or as a blob."""
    def digest(row):
        total = hashlib.sha256()
        for value in row:
            data = value if isinstance(value, bytes) else str(value).encode()
            total.update(b"%d " % len(data))
            total.update(data)
        return total.hexdigest()

    with reading(ledger) as store:
        if tables is None:
            tables = [name for (name,) in store.execute(
                "SELECT name FROM sqlite_master WHERE type='table'")]
        found = {}
        for table in tables:
            names = [row[1] for row in store.execute(f"PRAGMA table_info({table})")
                     if row[1] not in left_out.get(table, ())]
            found[table] = sorted(map(digest, store.execute(f"SELECT {','.join(names)} FROM {table}")))
        return found


def record(ledger):
    return contents(ledger, RECORD, {"events": {"created_at_ms", "attempts"}})


def committed(ledger):
    """The inputs of a ledger that is whole."""
    with reading(ledger) as store:
        assert store.execute("PRAGMA integrity_check").fetchall() == [("ok",)]
        return store.execute("SELECT count(*) FROM inputs").fetchone()[0]


def unanswered(ledger):
    """The keys of the orders that have no answer in the ledger."""
    with reading(ledger) as store:
        return {key for (key,) in store.execute(
            "SELECT delivery_id FROM event_routes JOIN events USING(ordinal) WHERE acknowledged=0")}


def answer_all(run, ledger):
    """Waits until every order in the ledger has its answer there, or the run is over."""
    until = time.monotonic() + 60
    while unanswered(ledger) and run.child.poll() is None:
        assert time.monotonic() < until, "NOT COMPARED: an order got no answer"
        time.sleep(.005)


def all_sent(expected, without_answer):
    """Every order arrived, and only one that had no answer in the ledger came twice."""
    sent = orders()
    assert sorted(set(sent)) == expected, "other orders"
    keys = [key for key, _ in sent]
    assert {key for key in keys if keys.count(key) > 1} <= without_answer, "an order came twice"


def ended_by_name(errors, document):
    """One sentence has the limit, every part of it and the option to raise."""
    sentences = [text for text in errors.splitlines() if "the run needed more memory" in text]
    assert len(sentences) == 1, errors
    for part in (f"its process memory limit of {document['process_memory_limit']} bytes",
                 *(f"{name} {document[name]}" for name in (*PARTS, "stores")),
                 f"; start again with a larger {LIMIT}: the run goes on from its ledger"):
        assert part in sentences[0], (part, sentences[0])


def divided(base, work):
    """A plan starts nothing. It names the limit that auto takes and what the stores get of it."""
    line = [*base, "--warmup", history(work / "history.csv", 1_000), "--ledger", work / "ledger"]
    usual = plan(line)
    assert next(iter(usual.items())) == ("program_name", "pineforge-live"), usual
    smallest = usual["engine_parts"]["smallest_stores"]
    least = sum(usual[name] for name in PARTS) + smallest
    # 48 MiB more for the stores and 16 that stay free for the script, as for a backtest.
    assert (usual["minimum_bytes"], usual["total_bytes"]) == (least, least + 64 * MIB), usual
    # As for a backtest, 8 MiB for the shell and the system's pages and 4 MiB for small files
    # (container_share in runner/batch_memory.cpp). Its files grow with the inputs, so there is
    # no number for a machine that keeps them in memory.
    assert usual["container_disk_bytes"] == -(-(least + 76 * MIB) // MIB) * MIB, usual
    assert usual["files_bytes"] is None and usual["container_bytes"] is None, usual
    assert "process_memory_limit" not in usual, usual
    # The stores never pass their usual sizes. Without a limit they are what auto leaves them.
    most = plan([*line, LIMIT, str(1 << 39)])["stores"]
    assert usual["stores"] == min(smallest + 48 * MIB, most), usual
    # Expectation corrected: at the smallest limit the smallest sizes alone -> 4 MiB more, because
    # docs/pages/memory-management.md now says so where memory can go to files. Elsewhere it is as before.
    for settings in ({"PINEFORGE_HEAP_FILES": "off"}, {"PINEFORGE_WORK_FILE_LIMIT_BYTES": str(1 << 30)}):
        assert plan([*line, LIMIT, str(least)], settings) == \
            {**usual, "process_memory_limit": least, "stores": smallest}, settings
    for value, limit, stores in (("auto", least + 64 * MIB, smallest + 48 * MIB),
                                 (least, least, smallest + 4 * MIB),
                                 (least + 10 * MIB, least + 10 * MIB, smallest + 5 * MIB),
                                 (least + 100 * MIB, least + 100 * MIB, smallest + 84 * MIB),
                                 (1 << 40, 1 << 40, most)):
        expected = {**usual, "process_memory_limit": limit, "stores": min(stores, most)}
        assert plan([*line, LIMIT, str(value)]) == expected, value
        assert plan(line, {VARIABLE: str(value)}) == expected, value
    for given in (8 * MIB, 16 * MIB, 32 * MIB, 64 * MIB):
        document = plan([*line, LIMIT, "auto", "--memory-limit", str(given)])
        number = sum(document[name] for name in PARTS) + given + 16 * MIB
        assert (document["stores"], document["total_bytes"], document["process_memory_limit"]) == \
            (given, number, number), document
    assert not list(work.glob("ledger*")), "a plan made a ledger"


def refused(host, base, work):
    """What has no largest number and what is no number is named before a ledger is made."""
    ledger = work / "ledger"
    line = [*base, "--warmup", history(work / "history.csv", 10), "--ledger", ledger]
    for kind in ("commands", "full") if host == "native" else ():
        kept = ("--native-event-retention", kind)
        for start, asked in (([LIMIT, "auto"], "the process memory limit"), ([PLAN], PLAN)):
            text = refusal([*line, *kept, *start], ledger)
            assert f"{asked} cannot be combined with {' '.join(kept)}: the events that it keeps " \
                   "grow with the inputs" in text, text
    for value in ("", "64M", "-1", "+1", " 1", str(1 << 64)):
        for name, options, settings in ((LIMIT, [LIMIT, value], {}), (VARIABLE, [], {VARIABLE: value})):
            text = refusal([*line, *options], ledger, settings)
            assert f"{name} requires auto or a whole number of bytes up to {(1 << 64) - 1}" in text, text
    text = refusal([*base, "--warmup", work / "missing.csv", "--ledger", ledger, PLAN], ledger)
    assert "cannot read artifact" in text and "missing.csv" in text, text


def memory_folder(base, work):
    """The rows of the report need files. In memory they have no largest number."""
    with tempfile.TemporaryDirectory(dir="/dev/shm") as directory:
        ledger = Path(directory) / "ledger"
        text = refusal([*base, "--warmup", history(work / "history.csv", 10), "--ledger", ledger,
                        LIMIT, "auto"], ledger)
    assert "the process memory limit needs files beside the ledger" in text and "tmpfs" in text, text


def nameless(pid):
    """The sizes of the files without a name that this program has open."""
    sizes = []
    for entry in Path(f"/proc/{pid}/fd").iterdir():
        with contextlib.suppress(FileNotFoundError):
            file = entry.stat()
            if stat.S_ISREG(file.st_mode) and not file.st_nlink:
                sizes.append(file.st_size)
    return sizes


def from_a_pipe(base, work):
    """A history that comes through a pipe gives the plan, the lines and the rows of its file, with a limit
    as without one, and one that breaks off in the middle of a row ends both alike. It lies in a file beside
    the ledger, and that is gone when the first new input comes, for a run can go on for months. A pipe with
    something else in it is refused at its first line, for it may have no end. A ledger in memory has no room
    for the file, and there the pipe is refused."""
    bars, inputs = 5_000, inputs_after(5_000, 40)
    file = history(work / "history.csv", bars)

    def line(ledger, warmup, *options):
        return [*base, "--report-jsonl", "--warmup", warmup, "--ledger", work / ledger, *options]

    with piped(file) as pipe:
        assert plan(line("none", pipe)) == plan(line("none", file))
    code, lines, errors, _ = finished(line("whole", file), work, inputs)
    assert code == 0, f"NOT COMPARED: {errors}"
    for ledger, options in (("free", ()), ("limited", (LIMIT, "auto"))):
        with piped(file) as pipe:
            code, answer, errors, _ = finished(line(ledger, pipe, *options), work, inputs)
        assert (code, answer) == (0, lines), (ledger, code, errors)
        assert contents(work / ledger) == contents(work / "whole"), f"{ledger}: other rows"

    broken, ends = work / "broken.csv", []
    broken.write_bytes(file.read_bytes()[:-20])
    for options in ((), (LIMIT, "auto")):
        with piped(broken) as pipe:
            code, _, errors, _ = finished(line("broken", pipe, *options), work, [])
        ends.append((code, errors))
    assert ends[0] == ends[1] and ends[0][0] == 1, ends

    with piped(file) as pipe, Run(line("waits", pipe, LIMIT, "auto")) as run:
        assert run.give(inputs[0]), run.end()
        sizes = nameless(run.child.pid)
    assert sizes, "NOT COMPARED: the test sees no file without a name"
    assert file.stat().st_size not in sizes, sizes

    # This one ends after 64 MiB, so that a run that reads on ends too.
    other, taken = work / "other.pipe", []
    os.mkfifo(other)

    def write():
        with contextlib.suppress(BrokenPipeError), other.open("wb", buffering=0) as pipe:
            for _ in range(64):
                taken.append(pipe.write(b"y\n" * (MIB // 2)))

    for options in ((), (LIMIT, "auto")):
        taken.clear()
        writer = threading.Thread(target=write, daemon=True)
        writer.start()
        code, _, errors, _ = finished(line("other", other, *options), work, [])
        writer.join(60)
        assert code == 1 and "warmup CSV header must be timestamp,open,high,low,close,volume" in errors, errors
        assert sum(taken) < 8 * MIB, f"{options}: {sum(taken)} bytes were read behind a line that is refused"

    unread = work / "unread.pipe"
    os.mkfifo(unread)
    with tempfile.TemporaryDirectory(dir="/dev/shm") as directory:
        ledger = Path(directory) / "ledger"
        for asked in ([LIMIT, "auto"], [PLAN]):
            text = refusal([*base, "--warmup", unread, "--ledger", ledger, *asked], ledger)
            assert f"the memory of a run can only be counted for regular bar files: {unread}\n" in text, text


def few_calls(base, work):
    """A script that trades all the time goes to its files less than once for each trade, also at the smallest
    limit, and it writes the same lines and rows as without one."""
    bars, inputs, wrong = 8_000, inputs_after(8_000, 3), []
    line = [*base, "--report-jsonl", "--warmup", history(work / "history.csv", bars), "--ledger"]

    def ended(name, *options):
        before = file_calls()
        code, lines, errors, _ = finished([*line, work / name, *options], work, inputs)
        calls = file_calls() - before
        assert code == 0, (name, errors)
        return (lines, contents(work / name)), calls

    usual, free = ended("free")
    trades, least = counted(work / "free")[0], plan([*line, work / "ledger"])["minimum_bytes"]
    assert trades > bars // 4 - 20, f"NOT COMPARED: {trades} closed trades"
    for limit in (least, least * 11 // 10):
        answer, calls = ended(f"limit_{limit}", LIMIT, str(limit))
        print(f"limit {limit}: {trades} trades, {calls} calls, {free} without a limit, "
              f"{(calls - free) / trades:.3f} more for each trade", flush=True)
        if answer != usual or calls - free >= trades:
            wrong.append((limit, answer == usual, calls, free))
    assert not wrong, wrong


def below_minimum(base, work):
    """One byte below the smallest limit is refused, and the smallest limit is enough."""
    bars, ledger = 5_000, work / "ledger"
    line = [*base, "--warmup", history(work / "history.csv", bars), "--ledger", ledger]
    document = plan(line)
    least = document["minimum_bytes"]
    for options, settings in (([LIMIT, str(least - 1)], {}), ([], {VARIABLE: str(least - 1)})):
        text = refusal([*line, *options], ledger, settings)
        for part in (f"the process memory limit of {least - 1} bytes is below the {least} bytes that "
                     "this run needs", *(f"{name} {document[name]}" for name in PARTS), f"raise {LIMIT}"):
            assert part in text, (part, text)
    code, _, errors, used = finished([*line, LIMIT, str(least)], work, inputs_after(bars, 40))
    assert code == 0 and not above(used, least, "the smallest limit"), (code, used, least, errors)


def numbers(host, base, work, shapes):
    """The whole run stays at or under the number that stood before its start, and it writes what
    it writes without a limit. The number does not know the trades."""
    named, wrong = {}, []
    for bars, trades in shapes:
        with tempfile.TemporaryDirectory(dir=work) as directory:
            here, settings = Path(directory), turns(bars, trades)
            free, limited = here / "free", here / "limited"
            line = [*base, "--report-jsonl", "--warmup", history(here / "history.csv", bars), "--ledger"]
            inputs = inputs_after(bars, 3)
            code, lines, errors, most = finished([*line, free], here, inputs, settings)
            assert code == 0 and counted(free)[0] == trades, f"NOT COMPARED: exit {code}: {errors}"
            line += [limited, LIMIT, "auto"]
            document = plan(line, settings)
            number, limit = document["total_bytes"], document["process_memory_limit"]
            code, answer, errors, used = finished(line, here, inputs, settings)
            same = code == 0 and answer == lines and contents(limited) == contents(free)
            print(f"{host}: {bars} bars, {trades} closed trades: number {number}, limit {limit}, "
                  f"peak {used}, peak / number {used / number:.3f}, peak without a limit {most}, "
                  f"exit {code}, {'the same' if same else 'other'} rows and lines {errors}", flush=True)
            named.setdefault(bars, set()).add(number)
            if not same or limit != number or above(used, number, f"{bars} bars, {trades} trades"):
                wrong.append((bars, trades))
    assert not wrong and all(len(found) == 1 for found in named.values()), (wrong, named)


def steady(kind, host, base, work, few, many, limited=True):
    """More inputs need no more memory. The run closes a trade at every bar and saves its whole
    report now and then: as one text while that is short, later in pieces."""
    mode, options = KINDS[kind]
    bars, ledger, settings = 1_000, work / "ledger", {"TEST_TRADE_STEP": "1"}
    given = tick_input if mode == "ticks" else lambda bars, index: bar_input(bars + index)
    line = [mode if word == "bars" else word for word in base]
    line += [*options, "--warmup", history(work / "history.csv", bars), "--ledger", ledger,
             "--report-jsonl=delta", "--checkpoint-interval", "100"]
    if limited:
        line += [LIMIT, str(plan(line, settings)["minimum_bytes"])]
    peaks = []
    with Run(line, settings) as run:
        for index in range(many):
            assert run.give(given(bars, index)), (index, run.end())
            if index + 1 in (few, many):
                peaks.append(peak(run.child.pid))
        code, errors = run.end()
    print(f"{host}, {kind}: peak {peaks[0]} after {few} inputs, {peaks[1]} after {many}: "
          f"{peaks[1] - peaks[0]} bytes more", flush=True)
    assert code == 0, errors
    with reading(ledger) as store:
        saved = store.execute("SELECT input_cursor, length(payload) FROM report_checkpoints").fetchall()
    assert any(size < MIB for _, size in saved) and any(
        cursor <= few and size > MIB for cursor, size in saved), f"NOT COMPARED: saved reports {saved}"
    assert not limited or not above(peaks[1] - peaks[0], MIB, "more inputs add"), peaks


def resumed(base, work, other=None):
    """A ledger that was stopped in the middle, with or without a limit, goes on under one: with
    the rows of a run that never stopped, and every order once."""
    bars, inputs = 200, inputs_after(200, 40)
    with receiver() as webhook:
        line = [*base, *webhook, "--report-jsonl=delta", "--warmup", history(work / "history.csv", bars)]
        whole = work / "whole"
        code, _, errors, _ = finished([*line, "--ledger", whole], work, inputs)
        expected = record(whole), orders()
        assert code == 0 and expected[1], f"NOT COMPARED: exit {code}, no order: {errors}"
        starts = {"without a limit": line, "with a limit": [*line, LIMIT, "auto"]}
        if other:
            starts["by the other program"] = [other, *line[1:]]
        for name, start in starts.items():
            ledger = work / name.replace(" ", "_")
            with Run([*start, "--ledger", ledger]) as run:
                for text in inputs[:17]:
                    assert run.give(text), (name, run.end())
                answer_all(run, ledger)
                run.child.send_signal(signal.SIGTERM)
                code, errors = run.end()
            assert code == 0 and committed(ledger) == 17, (name, code, errors)
            code, _, errors, _ = finished([*line, "--ledger", ledger, LIMIT, "auto"], work, inputs)
            assert code == 0, (name, errors)
            assert record(ledger) == expected[0], f"{name}: other rows"
            assert orders() == expected[1], f"{name}: other orders"


@contextlib.contextmanager
def keeping(base, work, how, count=40):
    """A script that keeps 8 MiB more at every input. Gives its command, its inputs and settings,
    and the rows, orders and lines of a run that has the memory for all of them."""
    bars, inputs = 50, inputs_after(50, count)
    settings = {"TEST_KEEP_FROM": str(bars), "TEST_KEEP_BYTES": str(8 * MIB),
                "TEST_LEAVE_BYTES": "0", "TEST_MEMORY_END": how}
    with receiver() as webhook:
        line = [*base, *webhook, "--status-file", work / "status.json", "--ledger-unbounded",
                "--report-jsonl=delta", "--warmup", history(work / "history.csv", bars)]
        whole = work / "whole"
        code, lines, errors, _ = finished([*line, "--ledger", whole], work, inputs, settings)
        expected = record(whole), orders(), lines
        assert code == 0 and expected[1], f"NOT COMPARED: exit {code}, no order: {errors}"
        yield line, inputs, settings, expected


def outgrows(base, work):
    """A script keeps far more than its limit has room for. What finds none goes into files, and the
    run has the rows, orders and lines of one without a limit, also behind a stop in the middle."""
    with keeping(base, work, "throws") as (line, inputs, settings, expected):
        limited = [*line, "--ledger", work / "ledger", LIMIT]
        number = plan([*limited, "auto"], settings)["minimum_bytes"] + 4 * MIB
        limited += [str(number)]
        code, lines, errors, used = finished(limited, work, inputs, settings)
        print(f"limit {number}, peak with the pages of the files {used}, exit {code} after "
              f"{committed(work / 'ledger')} inputs", flush=True)
        assert code == 0, errors
        assert (record(work / "ledger"), orders(), lines) == expected, "other rows, orders or lines"
        ledger = work / "stopped"
        limited = [*line, "--ledger", ledger, LIMIT, str(number)]
        with Run(limited, settings) as run:
            for text in inputs[:30]:
                assert run.give(text), run.end()
            answer_all(run, ledger)
            run.child.send_signal(signal.SIGTERM)
            code, errors = run.end()
        assert code == 0 and committed(ledger) == 30, (code, errors)
        code, _, errors, _ = finished(limited, work, inputs, settings)
        assert code == 0, errors
        assert (record(ledger), orders()) == expected[:2], "other rows or orders behind a stop"


def small_disk(base, work):
    """The disk takes only 8 MiB of what a script keeps. The script gets what is left of the limit all
    the same, so a run that needs no file ends as well as without one."""
    with keeping(base, work, "throws", 10) as (line, inputs, settings, expected):
        line += ["--ledger", work / "ledger"]
        line += [LIMIT, str(plan(line, settings)["minimum_bytes"] + 4 * MIB)]
        code, lines, errors, _ = finished([sys.executable, "-I", "-S", "-c", SMALL_FILES, *line],
                                          work, inputs, settings)
        assert code == 0, errors
        assert (record(work / "ledger"), orders(), lines) == expected, "other rows, orders or lines"


def matrices(base, work):
    """The cells of a matrix of numbers are C code's, and that knows no file. They have their room also
    behind a list that has taken all the memory that C++ code may have."""
    inputs = inputs_after(50, 40)
    settings = {"TEST_KEEP_FROM": "50", "TEST_KEEP_BYTES": str(12 * MIB), "TEST_LEAVE_BYTES": "0",
                "TEST_MEMORY_END": "throws", "TEST_KEEP_MATRICES": "2"}
    whole, ledger = work / "whole", work / "ledger"
    line = [*base, "--ledger-unbounded", "--report-jsonl=delta",
            "--warmup", history(work / "history.csv", 50), "--ledger"]
    code, lines, errors, _ = finished([*line, whole], work, inputs, settings)
    assert code == 0, f"NOT COMPARED: exit {code}: {errors}"
    line += [ledger]
    line += [LIMIT, str(plan(line, settings)["minimum_bytes"] + 320 * MIB)]
    code, answer, errors, _ = finished(line, work, inputs, settings)
    assert code == 0, errors
    assert answer == lines and record(ledger) == record(whole), "other lines or rows"


def fed(line, inputs, quiet):
    """A run that gets its inputs with so many seconds behind each: its exit code, the digest of
    every line it wrote and its error text."""
    with tempfile.TemporaryFile() as output, tempfile.TemporaryFile() as errors:
        with subprocess.Popen(line, bufsize=0, stdin=subprocess.PIPE, stdout=output, stderr=errors) as run, \
                contextlib.suppress(BrokenPipeError):  # it has ended
            for text in inputs:
                run.stdin.write(text.encode("ascii"))
                time.sleep(quiet)
        output.seek(0)
        errors.seek(0)
        return (run.returncode, [hashlib.sha256(text).hexdigest() for text in output],
                errors.read().decode())


def container(base, work):
    """By hand, with docker and PINEFORGE_PROCESS_MEMORY_IMAGE, in which the program and the library
    load. Each scene has a container of the size that the plan names, and one for the smallest limit.
    There is no swap. The system of the container never ends the run, which writes what it writes
    without a limit."""
    # The time zones too, because the hash of the state takes in the files that it reads of them.
    folders = {Path(base[0]).resolve().parent, Path(base[3]).resolve().parent, work.resolve(),
               Path("/usr/share/zoneinfo")}
    wrong = []
    for number, (what, (kept, count, quiet)) in enumerate(SCENES.items()):
        inputs = inputs_after(50, count)
        settings = {"TEST_KEEP_BYTES": "0", "TEST_LEAVE_BYTES": "0", "TEST_MEMORY_END": "throws",
                    "TMPDIR": str(work), **{name: str(value) for name, value in kept.items()}}
        whole = work / f"whole_{number}"
        line = [*base, "--report-jsonl=delta", "--warmup", history(work / "history.csv", 50), "--ledger"]
        code, lines, errors, _ = finished([*line, whole], work, inputs, settings)
        assert code == 0, f"NOT COMPARED: exit {code}: {errors}"
        document = plan([*line, work / "planned"], settings)
        least = document["minimum_bytes"]
        for limit, size in (("auto", document["container_disk_bytes"]),
                            (str(least), whole_mib(least + 12 * MIB))):
            ledger = work / f"ledger_{number}_{limit}"
            began = time.monotonic()
            code, answer, errors = fed([
                "docker", "run", "--rm", "-i", "--network=none", f"--user={os.getuid()}:{os.getgid()}",
                f"--memory={size}", f"--memory-swap={size}",
                *(f"--volume={folder}:{folder}" for folder in folders),
                *(f"--env={name}={value}" for name, value in settings.items()),
                os.environ["PINEFORGE_PROCESS_MEMORY_IMAGE"], "sh", "-c", TELL_THE_CONTAINER, "sh",
                *line, ledger, LIMIT, limit], inputs, quiet)
            same = code == 0 and answer == lines and record(ledger) == record(whole)
            print(f"{what}, limit {limit}, container of {size // MIB} MiB: exit {code}, "
                  f"{time.monotonic() - began - quiet * count:.1f} s, {'the same' if same else 'other'} "
                  f"lines and rows, {errors[-120:]!r}", flush=True)
            if not same:
                wrong.append((what, limit, code))
    assert not wrong, wrong


def exhausted(how, base, work):
    """A script needs more than there is, and nothing may go into files: the run ends by name with
    whole inputs in its ledger. A start with a larger limit gives the rows of a run that never
    stopped, and every order once."""
    ledger, end = work / "ledger", work / "end"
    with keeping(base, work, how) as (line, inputs, settings, expected):
        settings["PINEFORGE_HEAP_FILES"] = "off"  # with files for it no memory ever ends
        line += ["--ledger", ledger]
        limited = [*line, LIMIT, "auto"]
        document = plan(limited, settings)
        number, given = document["total_bytes"], 0
        with Run(watched(limited, end), settings) as run:
            while given < len(inputs) and run.give(inputs[given]):
                given += 1
                answer_all(run, ledger)
            _, errors = run.end()
        code, used = seen(end)
        stored, without_answer = committed(ledger), unanswered(ledger)
        print(f"{how}: number {number}, peak {used}, exit {code} after {stored} inputs", flush=True)
        assert code == 1 and not above(used, number, how), (code, used, number, errors)
        ended_by_name(errors, document)
        # An input can be stored and the run end before it says so.
        assert 0 < stored < len(inputs) and stored in (given, given + 1), (given, stored)
        code, _, errors, _ = finished([*line, LIMIT, str(number + 512 * MIB)], work, inputs, settings)
        assert code == 0, errors
        assert record(ledger) == expected[0], "other rows"
        all_sent(expected[1], without_answer)


def goes_on(base, work):
    """The script takes all memory and gives a little back, so it runs out anywhere in the program.
    Nothing may go into files. The run comes to its end or ends by name, and no row and no order is
    lost or wrong."""
    ended = 0
    with keeping(base, work, "goes on") as (line, inputs, settings, expected):
        settings["PINEFORGE_HEAP_FILES"] = "off"
        for left in (0, 4, 16, 64, 256):
            settings["TEST_LEAVE_BYTES"] = str(left * 1024)
            ledger = work / f"left_{left}"
            limited = [*line, "--ledger", ledger, LIMIT]
            document = plan([*limited, "auto"], settings)
            number = document["total_bytes"]
            code, _, errors, used = finished([*limited, "auto"], work, inputs, settings)
            print(f"{left} KiB left: number {number}, peak {used}, exit {code} after "
                  f"{committed(ledger)} inputs", flush=True)
            assert not above(used, number, f"{left} KiB left"), (used, number)
            if code:
                ended_by_name(errors, document)
                ended += 1
            without_answer = unanswered(ledger)
            code, _, errors, _ = finished([*limited, str(number + 512 * MIB)], work, inputs, settings)
            assert code == 0, (left, errors)
            assert record(ledger) == expected[0], f"{left} KiB left: other rows"
            all_sent(expected[1], without_answer)
    assert ended, "NOT COMPARED: the memory never ran out outside the script"


def full_disk(base, work):
    """The rows of a limited report do not move to memory when their file takes no more."""
    bars, inputs = 5_000, inputs_after(5_000, 3)
    settings = turns(bars, 1_000)
    line = [*base, "--warmup", history(work / "history.csv", bars), "--ledger"]
    code, _, errors, _ = finished([*line, work / "free"], work, inputs, settings)
    assert code == 0, f"NOT COMPARED: {errors}"
    line += [work / "ledger", LIMIT, "auto"]
    code, _, errors, _ = finished(line, work, inputs,
                                  {**settings, "PINEFORGE_LIVE_TEST_SPOOL_FILE_LIMIT": "4096"})
    assert code == 1 and "cumulative report spool write failed: File too large" in errors, (code, errors)
    code, _, errors, _ = finished(line, work, inputs, settings)
    assert code == 0, errors
    assert record(work / "ledger") == record(work / "free"), "other rows"


def without(base, work, other):
    """Without a limit nothing changes: the same ledger, lines and messages as the other program,
    and no higher peak. The same where the feed ends while orders are on their way."""
    bars, inputs = 20_000, inputs_after(20_000, 50)
    settings = turns(bars, 1_000)
    line = [*base[1:], "--report-jsonl", "--warmup", history(work / "history.csv", bars), "--ledger"]
    programs = {"this": base[0], "other": other}
    found, peaks = {}, {}
    for name, program in programs.items():
        for attempt in range(3):
            ledger = work / f"{name}{attempt}"
            code, lines, errors, used = finished([program, *line, ledger], work, inputs, settings)
            assert code == 0, (name, errors)
            found.setdefault(name, []).append((lines, errors, rows(ledger)))
            peaks.setdefault(name, []).append(used)
    print(f"peaks of this program {peaks['this']}, of the other one {peaks['other']}", flush=True)
    assert found["this"] == found["other"], "other lines, messages or rows"
    assert not above(min(peaks["this"]), max(peaks["other"]), "without a limit"), peaks

    late, inputs = {}, inputs_after(200, 40)
    line = [*base[1:], "--report-jsonl", "--warmup", history(work / "short.csv", 200), "--ledger"]
    with receiver() as webhook:
        for name, program in programs.items():
            ledger = work / f"{name}_late"
            Receiver.may_answer.clear()
            with Run([program, *line, ledger, *webhook]) as run:
                lines = [run.give(text) for text in inputs]
                run.child.stdin.close()
                time.sleep(.5)
                waits = Receiver.taken and run.child.poll() is None
                Receiver.may_answer.set()
                code, errors = run.end()
            assert waits and code == 0, f"NOT COMPARED: exit {code}, no order was on its way: {errors}"
            late[name] = lines, run.rest, errors, contents(ledger), orders()
    assert late["this"] == late["other"], "other lines, messages, rows or orders at the end of the feed"


def run(case, host, program, module, *rest):
    *other, work = rest
    base = command(host, program, module, work)
    kind = case.replace("_large", "")
    if case in SHAPES:
        numbers(host, base, work, SHAPES[case])
    elif kind in KINDS:
        steady(kind, host, base, work, *((4_000, 8_000) if case == kind else (10_000, 100_000)))
    elif case == "growth":
        steady("bars", host, base, work, 10_000, 100_000, limited=False)
    elif case in ("throws", "ends"):
        exhausted(case, base, work)
    elif case == "refused":
        refused(host, base, work)
    else:
        {"divided": divided, "memory_folder": memory_folder, "below_minimum": below_minimum,
         "pipe": from_a_pipe, "resumed": resumed, "outgrows": outgrows, "small_disk": small_disk,
         "matrices": matrices, "container": container, "goes_on": goes_on, "full_disk": full_disk,
         "without": without, "few_calls": few_calls}[case](base, work, *other)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=os.environ.get("TMPDIR", Path.cwd())) as directory:
        run(*sys.argv[1:3], *map(Path, sys.argv[3:]), Path(directory))
