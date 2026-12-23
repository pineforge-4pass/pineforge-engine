"""The finalizer on a run's result file: what it promises for lines holds for blocks too.

It checks them one by one, and from the first fault on nothing comes out. The small files lie in
tests/fixtures/result_file. Those with a fault are put together here, with check sums that are right, so that the
fault itself has to be found.
"""
from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import resource
import struct
import subprocess
import sys
import threading

TOOL = Path(__file__).resolve().parent / "pineforge_sink_finalize.py"


def measure(prepared, times, letters, out):
    """One finalizer alone on a stream that is made while it reads. Prints what came out and how much memory it took.

    The stream has the two blocks of the file `prepared`, a head and rows, the rows `times` times. Then come an end, a
    report of `letters` letters and the last end. A process starts with the memory of the one that starts it, so little
    is loaded here, and nothing is read before the finalizer runs.
    """
    receive, send = os.pipe()
    answer, receipt = os.pipe()
    process = subprocess.Popen(
        [sys.executable, "-B", "-S", str(TOOL), "--in-fd", str(receive), "--out", out, "--receipt-fd", str(receipt),
         "--max-bytes", str(1 << 30)],
        pass_fds=(receive, receipt), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    os.close(receive)
    os.close(receipt)
    passed = hashlib.sha256()

    def drain():
        while part := process.stdout.read(1 << 16):
            passed.update(part)

    drainer = threading.Thread(target=drain)
    drainer.start()
    data = Path(prepared).read_bytes()
    size = int.from_bytes(data[16:24], "little")
    rows = data[size:]
    count = times * int.from_bytes(rows[24:32], "little")
    total, sent = 0, hashlib.sha256()
    since = hashlib.sha256()  # over what the next check sum covers
    with open(send, "wb") as sink:
        def give(part):
            nonlocal total
            total += len(part)
            sent.update(part)
            since.update(part)
            sink.write(part)

        def frame(kind, content):
            give(struct.pack("<8sHHIQQ8sII", b"PFRESULT", 1, 0, 48, 48 + content, 1, kind, 0, 0))

        def end(more):
            nonlocal since
            frame(b"end", 24 + 32)
            give(struct.pack("<II8sQ", more, 1, b"equity", count))
            made, since = since.digest(), hashlib.sha256()
            give(made)
            return made.hex()

        give(data[:size])
        for _ in range(times):
            give(rows)
        first = end(1)
        frame(b"report", letters + 3)
        give(b'"')
        for begin in range(0, letters, 1 << 16):
            give(b"x" * min(1 << 16, letters - begin))
        give(b'"\n')
        end(0)
    drainer.join()
    with open(answer, "rb") as file:
        receipt = file.read().decode()
    print(json.dumps({
        "errors": process.stderr.read().decode(), "code": process.wait(), "receipt": receipt, "rows": count,
        "bytes": total, "first_sum": first, "sent": sent.hexdigest(), "passed": passed.hexdigest(),
        "peak": resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss * (1 if sys.platform == "darwin" else 1024)}))


if __name__ == "__main__":
    measure(sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4])
    raise SystemExit


import io

import pytest

sys.path.insert(0, str(TOOL.parent))
sys.path.insert(0, str(TOOL.parent.parent / "tests"))

import pineforge_sink_finalize as finalizer
import pineforge_sink_finalize_test as lines
import test_result_file as files

TABLES = dict(zip(lines.TAGS, ("equity", "trades", "series", "events", "constant", "trace", "hashes")))
BOTH = pytest.mark.parametrize("stdout_mode", [False, True], ids=["file", "stdout"])

# A head whose tables have one column of whole numbers, and the size of an end behind it.
NUMBERED = ("equity", "trades", "series", "constant", "trace")
START = files.head({table: [["number", "i64", ""]] for table in NUMBERED})
END = 88 + 16 * len(NUMBERED)


def rows(table, *numbers):
    return files.block(table, [b"\0" + files.i64(*numbers)], len(numbers))


def whole(*parts):
    """These blocks between START and a right end."""
    data, counts = START + b"".join(parts), dict.fromkeys(NUMBERED, 0)
    for part in files.blocks(stream=io.BytesIO(data)):
        if part.kind in counts:
            counts[part.kind] += part.rows
    return files.ended(data, counts)


def finalize(tmp_path, data, stdout_mode, **options):
    return lines.invoke(tmp_path, data, out="-" if stdout_mode else None, receipt_pipe=stdout_mode, **options)


def receipt_of(counts, size, digest=None, **others):
    """`counts` has the rows of each table. Without a `digest` it is the receipt of a refusal."""
    counts = {f"count_{tag.lower()}": counts.get(table, 0) for tag, table in TABLES.items()}
    return {"complete": digest is not None, **counts, "sink_bytes": size, "sha256": digest or "",
            "finalizer_version": "1.1.0", **others}


def blocks_within(data, size):
    """The blocks of `data` that end within `size` bytes, and their rows by table."""
    end, counts = 0, {}
    for part in files.blocks(stream=io.BytesIO(data)):
        if part.at + part.length > size:
            break
        end = part.at + part.length
        counts[part.kind] = counts.get(part.kind, 0) + part.rows
    return data[:end], counts


def assert_passed(made, data, stdout_mode):
    result, receipt, out, spool = made
    assert (result.returncode, result.stderr) == (0, b"")
    assert (result.stdout if stdout_mode else out.read_bytes()) == data
    assert list(spool.iterdir()) == []


def assert_stopped(made, code, before, stdout_mode):
    """It refused the stream, and `before` is all that came out, in a file not even that."""
    lines.assert_failure(*made, code)
    if stdout_mode:
        assert made[0].stdout == before


@BOTH
@pytest.mark.parametrize("name", files.NAMES)
def test_small_files(tmp_path, name, stdout_mode):
    data = files.stored(name)
    made = finalize(tmp_path, data, stdout_mode)
    assert_passed(made, data, stdout_mode)
    first = next(part for part in files.blocks(stream=io.BytesIO(data)) if part.kind == "end")
    counts = {table: len(kept) for table, kept in files.kept(name)["tables"].items()}
    assert made[1] == receipt_of(
        counts, len(data), hashlib.sha256(data[:first.at + first.length - 32]).hexdigest())


@BOTH
def test_run_id(tmp_path, stdout_mode):
    data = files.stored("small")
    right = finalize(tmp_path, data, stdout_mode, extra=("--run-id", files.kept("small")["run_id"]))
    assert_passed(right, data, stdout_mode)
    assert_stopped(finalize(tmp_path, data, stdout_mode, extra=("--run-id", "another")), 3, b"", stdout_mode)


@BOTH
def test_a_stream_that_ends_too_early(tmp_path, stdout_mode):
    data = files.stored("whole")
    places = [1, 40]
    for part in files.blocks(stream=io.BytesIO(data)):
        places += [part.at + part.length // 2, part.at + part.length]
    for size in places[:-1]:
        before, counts = blocks_within(data, size)
        made = finalize(tmp_path, data[:size], stdout_mode)
        assert_stopped(made, 6, before, stdout_mode)
        assert made[1] == receipt_of(counts, size)


# The exit code, the blocks that are right, and what stands behind them.
FAULTS = {
    "something that is no block": (3, START, b"PINEFORGE" * 5),
    "a table that the head doesn't name": (3, START, files.block("events", [b"\0" + files.i64(1)])),
    "a column that can't be read": (3, START + rows("trades", 1), files.block("trace", [b"\7" + bytes(8)])),
    "times that are no whole numbers": (
        3, files.head({"equity": [["equity", "f64?", ""]]}), files.block("equity", [b"\0" + files.f64(1.0)])),
    "rows that are too long": (3, START, files.block("trace", [bytes(finalizer.BLOCK_BYTES)])),
    "a wrong count": (
        4, START + rows("trace", 7), files.ended(START + rows("trace", 7), dict.fromkeys(NUMBERED, 0))[-END:]),
    "a wrong check sum": (4, START + rows("trace", 7), whole(rows("trace", 8))[-END:]),
    "a byte behind the last end": (4, whole(rows("trace", 7)), b"\0"),
}


@BOTH
@pytest.mark.parametrize("code,before,behind", FAULTS.values(), ids=list(FAULTS))
def test_faults(tmp_path, code, before, behind, stdout_mode):
    assert_stopped(finalize(tmp_path, before + behind, stdout_mode), code, before, stdout_mode)


# In each of them the last block is the wrong one.
OUT_OF_ORDER = {
    "times that fall": [rows("equity", 5, 4)],
    "times that fall from block to block": [rows("equity", 5, 6), rows("equity", 5)],
    "a first trade 2": [rows("trades", 2)],
    "a trade twice": [rows("trades", 1, 1)],
    "a trade left out between blocks": [rows("trades", 1, 2), rows("trades", 4)],
    "a first row 1": [rows("series", 1)],
    "a row left out between blocks": [rows("series", 0), rows("series", 2)],
    "two rows of constants": [rows("constant", 1, 1)],
    "two blocks of constants": [rows("constant", 1), rows("constant", 1)],
}


@BOTH
@pytest.mark.parametrize("parts", OUT_OF_ORDER.values(), ids=list(OUT_OF_ORDER))
def test_rows_out_of_order(tmp_path, parts, stdout_mode):
    data = whole(*parts)
    assert files.fault_of(data) is None  # the reader alone has nothing against it
    assert_stopped(finalize(tmp_path, data, stdout_mode), 3, START + b"".join(parts[:-1]), stdout_mode)


@BOTH
def test_blocks_of_all_tables_mixed(tmp_path, stdout_mode):
    data = whole(rows("series", 0, 1), rows("equity", 5, 5), rows("trades", 1), rows("series", 2), rows("equity", 5, 6),
                 rows("trades", 2, 3), rows("constant", 9), rows("trace", 3, 1))
    assert_passed(finalize(tmp_path, data, stdout_mode), data, stdout_mode)


@BOTH
def test_long_blocks(tmp_path, stdout_mode):
    """Rows may have as many bytes as the bound. A report and a block of a later kind may have more."""
    bound, counts = finalizer.BLOCK_BYTES, {"trace": 1}
    size = bound - 68
    names = files.block("trace", [b"\6" + files.u32(1) + b"\0" + files.u64(size) + b"x" * size + files.packed(1)])
    assert len(names) == bound
    later = files.block("later", content=bytes(range(256)) * 10_000)
    first = files.ended(files.head({"trace": [["name", "str", ""]]}) + later + names, counts, more=1)
    report = files.block("report", content=b'"' + b"y" * 2 * bound + b'"\n')
    data = files.ended(first + report, counts, since=len(first) - 32)
    made = finalize(tmp_path, data, stdout_mode)
    assert_passed(made, data, stdout_mode)
    assert made[1] == receipt_of(counts, len(data), first[-32:].hex())
    made = finalize(tmp_path, data[:len(first) + bound + 7], stdout_mode)
    assert_stopped(made, 6, data[:len(first) + bound], stdout_mode)
    if stdout_mode:  # nobody reads on
        lines.assert_failure(*finalize(tmp_path, data, stdout_mode, close_stdout=True), 5)


@BOTH
def test_a_cap_stops_at_the_same_byte(tmp_path, monkeypatch, stdout_mode):
    """Whether the bytes come one by one or many at once, and also where a block ends."""
    data = files.stored("whole")
    ends = [part.at + part.length for part in files.blocks(stream=io.BytesIO(data))]
    source, answer, out = tmp_path / "in.pfr", tmp_path / "receipt", tmp_path / "out.pfr"
    source.write_bytes(data)
    read, write = os.read, os.write
    for cap in (1, ends[0] - 1, ends[3], ends[3] + 40, len(data) - 1, len(data)):
        fits = cap == len(data)
        before, counts = blocks_within(data, cap)
        for most in (1, finalizer.CHUNK_BYTES):
            passed = bytearray()

            def give(fd, part):
                if fd != 1:
                    return write(fd, part)
                passed.extend(part)
                return len(part)

            with source.open("rb") as stream, answer.open("w+b") as receipt, monkeypatch.context() as patch:
                patch.setattr(os, "read", lambda fd, size: read(fd, min(size, most)))
                patch.setattr(os, "write", give)
                code = finalizer.main([
                    "--in-fd", str(stream.fileno()), "--out", "-" if stdout_mode else str(out),
                    "--receipt-fd", str(receipt.fileno()), "--max-bytes", str(cap)])
                taken = os.lseek(stream.fileno(), 0, os.SEEK_CUR)
                receipt.seek(0)
                made = json.loads(receipt.read())
            what = f"cap {cap}, {most} at once"
            assert (code, taken, made["sink_bytes"]) == ((0, cap, cap) if fits else (8, cap + 1, cap + 1)), what
            assert bytes(passed) == (before if stdout_mode else b""), what
            assert out.exists() is (fits and not stdout_mode), what
            if not fits:  # a file is looked into when all of it is there
                assert made == receipt_of(
                    counts if stdout_mode else {}, cap + 1, reason="sink_exhausted", cap_bytes=cap), what


def test_in_a_jail(tmp_path):
    """The program that gets installed, without the right to write a file, from a socket with three bytes at a time."""
    data = files.stored("whole")
    made = finalize(tmp_path, data, True, launcher=True, isolated=True, fsize_zero=True, unix_socket=True, tiny=True)
    assert_passed(made, data, True)


@pytest.mark.parametrize("long,stdout_mode", [("rows", False), ("rows", True), ("report", True)])
def test_memory_does_not_grow_with_the_stream(tmp_path, long, stdout_mode):
    count = 4096
    block = files.block("equity", [b"\0" + files.i64(*[1] * count), *[b"\0" + files.f64(*[1.5] * count)] * 2], count)
    columns = [["time_ms", "i64", ""], ["equity", "f64?", ""], ["open_profit", "f64?", ""]]
    prepared, out = tmp_path / "prepared", tmp_path / "out.pfr"
    prepared.write_bytes(files.head({"equity": columns}) + block)
    # How often the rows come and how many letters the report has, in one stream and in one four times as long.
    short = (64, 0) if long == "rows" else (1, 8 * finalizer.BLOCK_BYTES)
    streams = short, [4 * number for number in short]
    peaks = [], []
    for _ in range(lines.RSS_MEASUREMENT_PAIRS):
        for kept, (times, letters) in zip(peaks, streams):
            made = subprocess.run(
                [sys.executable, "-B", "-S", str(Path(__file__).resolve()), str(prepared), str(times), str(letters),
                 "-" if stdout_mode else str(out)], capture_output=True)
            assert made.returncode == 0, made.stderr.decode()
            made = json.loads(made.stdout)
            assert (made["code"], made["errors"]) == (0, "")
            assert json.loads(made["receipt"]) == receipt_of({"equity": made["rows"]}, made["bytes"], made["first_sum"])
            assert (made["passed"] if stdout_mode else hashlib.sha256(out.read_bytes()).hexdigest()) == made["sent"]
            kept.append(made["peak"])
    flat, measurement = lines.rss_flatness_verdict(*peaks)
    assert flat, measurement
