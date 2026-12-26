# SPDX-License-Identifier: Apache-2.0
"""What scripts/run_strategy.py reads from a CSV of bars: rows, sums and refusals.

usage: test_run_strategy_csv_read.py {stdlib|numpy}
"""
import hashlib
import os
from pathlib import Path
import sys
import tempfile
import threading
import warnings

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
if sys.argv[1:] == ["stdlib"]:
    sys.modules["numpy"] = None
import run_strategy as runner
import test_run_strategy_requests as requests
from test_batch_csv_read import (
    FIRST, GOOD, HEADER, MINUTE, NEXT, NO_VOLUME, SECOND, START, UNKNOWN, packed)

BOTH = HEADER + GOOD + NEXT
PIECE_ROWS = 2048  # the rows NumPy converts at once
MANY = [(100 + i % 7, 102, 99, 101, i % 5, START + i * MINUTE) for i in range(3 * PIECE_ROWS)]
SPELLINGS = {
    "plain": BOTH,
    "no end behind the last row": BOTH[:-1],
    "line ends of two bytes": BOTH.replace("\n", "\r\n"),
    "line ends of the other byte": BOTH.replace("\n", "\r"),
    "blank lines": HEADER + "\n" + GOOD + "\r\n\n" + NEXT + "\n\r\n",
    "quoted cells": '"timestamp",open,high,"low",close,volume\n'
                    '"1000","1",2,"0.5",1.5,"3"\n61000,1.5,"2.5",1,"2",4\n',
    "spaces and a sign": HEADER + " 1000 , +1,2 ,\t0.5,1.5,3\n" + NEXT,
    "a digit separator, which NumPy does not take": HEADER + GOOD + "61000,1.5,2.5,1,2,0_4\n",
    # expectation corrected: ",x," -> ", ,", because a text behind the last column is refused (test_row_cells.py).
    "empty cells behind the last column": HEADER + "1000,1,2,0.5,1.5,3, ,\n" + NEXT,
    "another order, and a column of any text":
        "note,volume,close,low,high,open,timestamp\n"
        '"a ""b"",\r\nc",3,1.5,0.5,2,1,1000\n,4,2,1,2.5,1.5,61000\n',
}


def text(rows):
    return "".join(",".join(map(str, (row[5], *row[:5]))) + "\n" for row in rows)


def expected(kept, source=None):
    """The bytes of the rows kept, and the sum over the values of every row."""
    source = kept if source is None else source
    values = hashlib.sha256(b"pineforge:ohlcv:barc-le:v1\0" + b"".join(packed(source)))
    return b"".join(packed(kept)), values.hexdigest()


def chart(path, **bounds):
    bars, count, values = runner._load_bars(path, **bounds)
    assert count == len(bars)
    return bytes(bars), values


def request_bars(path, raw=None, **cut):
    bars, count, values, file_sum, _ = runner._load_aux_bars_snapshot(path, **cut)
    assert count == len(bars)
    assert file_sum == hashlib.sha256(path.read_bytes() if raw is None else raw).hexdigest()
    return bytes(bars), values


def odd_files(work):
    path = work / "odd.csv"
    for name, content in SPELLINGS.items():
        path.write_bytes(content.encode())
        assert chart(path) == expected([FIRST, SECOND]), name
        assert request_bars(path) == expected([FIRST, SECOND]), name
        assert runner._feed_timestamps(path) == [1000, 61000], name
    for name, content in NO_VOLUME.items():
        path.write_bytes(content.encode())
        assert chart(path) == request_bars(path) == expected(UNKNOWN), name
        assert runner._feed_timestamps(path) == [1000, 61000], name
    path.write_bytes(("\ufeff" + BOTH).encode())
    assert chart(path) == request_bars(path) == expected([FIRST, SECOND]), "a mark at the start"
    assert runner._feed_timestamps(path) == [1000, 61000], "a mark at the start"
    for name, content, line in (("a bad price", HEADER + GOOD + "61000,x,2,0.5,1.5,3\n", None),
                                ("a bad time", HEADER + "\n" + GOOD + "x,1,2,0.5,1.5,3\n", 4)):
        path.write_bytes(content.encode())
        message = ("could not convert string to float: 'x'" if line is None else
                   f"OHLCV CSV {path} line {line}: expected a decimal integer timestamp in the "
                   "signed 64-bit range, got 'x'")
        for reader in (chart, request_bars):
            try:
                got = reader(path)
            except ValueError as error:
                got = str(error)
            assert got == message, (name, reader.__name__, got)


def piece_ends(work):
    """A row that sends the file to csv may be the last of a piece or the first of the next."""
    path = work / "many.csv"
    for count in (PIECE_ROWS - 1, PIECE_ROWS, PIECE_ROWS + 1, 2 * PIECE_ROWS):
        path.write_text(HEADER + text(MANY[:count]), encoding="utf-8")
        assert chart(path) == request_bars(path) == expected(MANY[:count]), count
        assert runner._feed_timestamps(path) == [row[5] for row in MANY[:count]], count
    for odd in (PIECE_ROWS - 1, PIECE_ROWS, 2 * PIECE_ROWS - 1, 2 * PIECE_ROWS):
        lines = text(MANY).splitlines(keepends=True)
        lines[odd] = lines[odd].replace(",102,", ",1_02,")
        path.write_text(HEADER + "".join(lines), encoding="utf-8")
        assert chart(path) == request_bars(path) == expected(MANY), odd
        lines[odd] = "\n" + lines[odd].replace(str(MANY[odd][5]), f"{MANY[odd][5]}.0")
        path.write_text(HEADER + "".join(lines), encoding="utf-8")
        for reader in (chart, runner._feed_timestamps):
            try:
                got = reader(path)
            except ValueError as error:
                got = str(error)
            assert got == (f"OHLCV CSV {path} line {odd + 3}: expected a decimal integer timestamp "
                           f"in the signed 64-bit range, got '{MANY[odd][5]}.0'"), odd


def bounds(work):
    """The bounds choose the rows, the sum covers them all."""
    path = work / "many.csv"
    path.write_text(HEADER + text(MANY), encoding="utf-8")
    first, last = PIECE_ROWS - 10, 2 * PIECE_ROWS + 10
    start, end = MANY[first][5], MANY[last][5]
    for name, kept, limits in (
            ("both", MANY[first:last + 1], {"ohlcv_start_ms": start, "ohlcv_end_ms": end}),
            ("start", MANY[first:], {"ohlcv_start_ms": start}),
            ("end", MANY[:last + 1], {"ohlcv_end_ms": end}),
            ("none is left", [], {"ohlcv_end_ms": START - 1})):
        assert chart(path, **limits) == expected(kept, MANY), name
        assert runner._feed_timestamps(path, **limits) == [row[5] for row in kept], name
    assert request_bars(path, before_ms=end) == expected(MANY[:last], MANY)
    bars, count, _, _, any_rows = runner._load_aux_bars_snapshot(path, before_ms=START)
    assert (len(bars), count, any_rows) == (0, 0, True)


def notices(work):
    """Only a chart without rows is worth NumPy's warning."""
    path = work / "bars.csv"
    for name, content, reader, count in (
            ("blank lines", SPELLINGS["blank lines"], chart, 0),
            ("a full last piece", HEADER + text(MANY[:PIECE_ROWS]), chart, 0),
            ("request bars without rows", HEADER, request_bars, 0),
            ("a chart without rows", HEADER, chart, int(sys.modules["numpy"] is not None))):
        path.write_bytes(content.encode())
        with warnings.catch_warnings(record=True) as seen:
            warnings.simplefilter("always")
            reader(path)
        assert len(seen) == count, (name, [str(warning.message) for warning in seen])


def pipe(work):
    raw = (HEADER + text(MANY)).encode()
    for number, read in enumerate((chart, lambda path: request_bars(path, raw))):
        path = work / f"{number}.csv"
        os.mkfifo(path)
        writer = threading.Thread(target=path.write_bytes, args=(raw,), daemon=True)
        writer.start()
        assert read(path) == expected(MANY), number
        writer.join()


def pinned(work):
    """A pinned file of another symbol: every row, or the first fault of the whole text."""
    columns = ["timestamp", "time_close", "open", "high", "low", "close", "volume", "extra"]
    head = ",".join(columns) + "\n"
    body = "".join(f"{t},{t + MINUTE},{o},{h},{l},{c},{v},{i}\n"
                   for i, (o, h, l, c, v, t) in enumerate(MANY))

    def load(name, content):
        entry = dict(requests._manifest()["feeds"][0], timeframe="1", bytes=len(content),
                     sha256=requests._sha(content), columns=columns)
        root = work / name
        probe = requests._materialize(root, requests._manifest(feeds=[entry]),
                                      files=(content, requests.TAPE_CSV, requests.LIBRARY))
        try:
            loaded = runner.load_probe_requests(probe, {runner.REQUESTS_ROOT_ENV: str(root)})
        except runner.RequestsManifestError as error:
            return str(error)
        return loaded["feeds"][0]

    for name, content in (("whole", head + body), ("cut", (head + body)[:-1])):
        feed = load(name, content.encode())
        assert not isinstance(feed, str), feed
        assert bytes(feed["bar_array"]) == b"".join(packed(MANY)), name
        assert list(feed["close_ms"]) == [row[5] + MINUTE for row in MANY], name
        assert [(key, list(cells)) for key, cells in feed["extras"]] == [
            ("extra", list(map(float, range(len(MANY)))))], name
    for name, content, message in (
            ("header", b"open," + (head + body).encode(), f"header is not {','.join(columns)}"),
            ("byte", b"open," + (head + body).encode() + b"\xff", "is not UTF-8"),
            ("short", (head + body + "1,2,3\n").encode(),
             f"row {len(MANY) + 1} has 3 fields, not 8")):
        refused = load(name, content)
        assert isinstance(refused, str) and refused.endswith(message), (name, refused)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        for check in (odd_files, piece_ends, bounds, notices, pipe, pinned):
            place = Path(directory) / check.__name__
            place.mkdir()
            check(place)
            print(f"PASS {check.__name__} ({sys.argv[1]})")
