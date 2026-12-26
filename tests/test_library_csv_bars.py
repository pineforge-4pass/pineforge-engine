# SPDX-License-Identifier: Apache-2.0
"""Both Python programs read a CSV of bars by the reader in the strategy library: the file one
time, only the rows around an odd one through csv, and always what their own readers make of it.

usage: test_library_csv_bars.py <strategy library> [random files]
"""
import ctypes
from pathlib import Path
import random
import sys
import tempfile
from types import SimpleNamespace
import warnings

from test_run_strategy_csv_read import BOTH, GOOD, HEADER, MINUTE, NEXT, SPELLINGS, START
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "docker"))
import pf_bars
import run_json
import run_strategy

MODULE = Path(sys.argv[1]).resolve()
LIBRARY = ctypes.CDLL(str(MODULE))
WITHOUT = SimpleNamespace(strategy_set_aux_security_feed=None)  # a library from before the reader
FIRST, LAST = START + 3 * MINUTE, START + 20 * MINUTE


def request_bars(path, library):
    feed = run_json._AuxSecurityFeed(library, path, "1")
    return feed.bars, feed.count, feed.record


READERS = {
    "run_json.py, chart":
        lambda path, library: run_json.load_bars(path, MODULE if library is LIBRARY else None),
    "run_json.py, request bars": request_bars,
    "run_strategy.py, chart":
        lambda path, library: run_strategy._load_bars(path, library=library),
    "run_strategy.py, chart inside bounds":
        lambda path, library: run_strategy._load_bars(
            path, ohlcv_start_ms=FIRST, ohlcv_end_ms=LAST, library=library),
    "run_strategy.py, request bars":
        lambda path, library: run_strategy._load_aux_bars_snapshot(
            path, before_ms=LAST, library=library),
}
FILES = {
    **SPELLINGS,
    "a mark at the start": "\ufeff" + BOTH,
    "no rows": HEADER,
    "nothing at all": "",
    "no line end behind the names": HEADER[:-1],
    "a missing column": "timestamp,open,high,low,close\n1000,1,2,0.5,1.5\n",
    "a column named twice": "open," + HEADER + "1," + GOOD + "1.5," + NEXT,
    "a price that is no number": HEADER + GOOD + "61000,x,2,0.5,1.5,3\n",
    "a time with a fraction": HEADER + GOOD + "61000.5,1,2,0.5,1.5,3\n",
    "a time beyond 64 bits": HEADER + GOOD + "9223372036854775808,1,2,0.5,1.5,3\n",
    "a time with a separator": HEADER + GOOD + "61_000,1,2,0.5,1.5,3\n",
    "a short row": HEADER + GOOD + "61000,1,2\n",
    "an open quote at the end": HEADER + GOOD + '61000,1,2,0.5,1.5,"3\n',
    "a cell of two lines behind good rows": HEADER[:-1] + ",note\n1000,1,2,0.5,1.5,3,a\n"
                                            '61000,1.5,2.5,1,2,4,"b\nc"\n',
    "a letter beyond ASCII": HEADER[:-1] + ",note\n1000,1,2,0.5,1.5,3,a\n61000,1.5,2.5,1,2,4,\u00e9\n",
}
CELLS = ["0", "-0", "-0.0", "+3", "007", "1.", ".5", "1e5", "1E-7", "0.30000000000000004", "4.9e-324",
         "9007199254740993", "123456789012345678.75", "1.7976931348623157e308", "1e400", "1e-400",
         "nan", "-nan", "inf", " 7", "7\t", "1_0", '"8"', '"9.5" ', '"a""b"', "", "x", "0x10", ".", "1e",
         "-", "1,2", "\u0663", "\0", "20240101", "20241301", "1704067200000", "1704067260", "2024-01-01T00:00:00Z"]


def odd_file(dice):
    """Some thirty rows, nearly all plain; the columns stand in any order. One file in four is TradingView's, with its
    names and its times in seconds."""
    theirs = {"timestamp": "time", "volume": "Volume"} if dice.random() < 0.25 else {}
    names = HEADER[:-1].split(",") + ["note"] * dice.randrange(2)
    dice.shuffle(names)
    end = dice.choice(("\n", "\n", "\r\n", "\r"))
    rate, lines = dice.choice((0, 0.002, 0.02)), [",".join(theirs.get(name, name) for name in names)]
    for i in range(dice.randrange(1, 40)):
        price = round(dice.uniform(0.0001, 70000), dice.randrange(9))
        cells = {name: repr(price + dice.randrange(5)) for name in names}
        cells["timestamp"] = str((START + i * MINUTE) // (1000 if theirs else 1))
        lines.append(",".join(dice.choice(CELLS) if dice.random() < rate else cells[name] for name in names))
        if dice.random() < rate:
            lines.append("")
    raw = bytearray((end.join(lines) + end * dice.randrange(2)).encode())
    if dice.random() < 0.2:
        raw[dice.randrange(len(raw))] = dice.choice(b',"\n\r x0\0\xff')
    return bytes(raw)


def outcome(read, path, library):
    with warnings.catch_warnings(record=True) as said:
        warnings.simplefilter("always")
        try:
            got = tuple(bytes(part) if isinstance(part, ctypes.Array) else part
                        for part in read(path, library))
        except Exception as error:
            got = type(error).__name__, str(error), getattr(error, "code_args", None)
    return got, [str(warning.message) for warning in said]


def same(work, count):
    """Rows, sums, refusals and warnings are those of the program without the library's reader."""
    path, taken, left = work / "bars.csv", 0, 0
    answer = pf_bars.read_csv_bars

    def counted(*given, **options):
        nonlocal taken, left
        found = answer(*given, **options)
        if given[0] is not None and given[0] is not WITHOUT:
            taken, left = taken + (found is not None), left + (found is None)
        return found

    pf_bars.read_csv_bars = counted
    dice = random.Random(20261223)
    contents = [content.encode() for content in FILES.values()]
    for content in (*contents, *(odd_file(dice) for _ in range(count))):
        path.write_bytes(content)
        for name, read in READERS.items():
            got, expected = (outcome(read, path, library) for library in (LIBRARY, WITHOUT))
            assert got == expected, f"{name}: {content!r}: {got} instead of {expected}"
    pf_bars.read_csv_bars = answer
    assert taken > count and left > count // 10, f"NOT COMPARED: {taken} files taken, {left} left"


def steps(work):
    path, rows, slow = work / "bars.csv", 100_000, []
    lines = [f"{START + i * MINUTE},{27000 + i % 997}.25,27998.5,26999.75,27000.5,{10 + i % 89}.642812\n"
             for i in range(rows)]
    for odd in (rows // 3, rows // 2):
        lines[odd] = lines[odd].replace(",27998.5,", ", 27998.5,")
    path.write_text(HEADER + "".join(lines), encoding="ascii")
    size, by_csv = path.stat().st_size, pf_bars._csv_unknown_rows

    def counted(*given):
        for row in by_csv(*given):
            slow.append(row)
            yield row

    pf_bars._csv_unknown_rows = counted
    for name, read in READERS.items():
        slow.clear()
        begin = bytes_read()
        read(path, LIBRARY)
        passes = (bytes_read() - begin) / size
        print(f"{name}: the file {passes:.3f} times, {len(slow)} of {rows} rows by csv")
        assert 1 <= passes < 1.1, f"{name}: the file is read {passes:.2f} times"
        assert 2 <= len(slow) < rows // 100, f"{name}: {len(slow)} of {rows} rows went through csv"
    pf_bars._csv_unknown_rows = by_csv
    # The library reads TradingView's file, too, and none of it goes the programs' own way.
    path.write_text("time,open,high,low,close,Volume\n" + "".join(
        line.replace("000,", ",", 1) for line in lines if ", " not in line), encoding="ascii")
    answer = pf_bars.read_csv_bars

    def whole(*given, **options):
        bars = answer(*given, **options)
        assert bars is not None, "the library's reader leaves TradingView's file"
        return bars

    pf_bars.read_csv_bars = whole
    for read in READERS.values():
        read(path, LIBRARY)
    pf_bars.read_csv_bars = answer


def bytes_read():
    """All bytes that this process has got from files so far."""
    name, count = Path("/proc/self/io").read_text().split()[:2]
    assert name == "rchar:", "NOT COMPARED: the system doesn't count the bytes"
    return int(count)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        steps(Path(directory))
        same(Path(directory), int(sys.argv[2]) if len(sys.argv) > 2 else 500)
    print("PASS test_library_csv_bars")
