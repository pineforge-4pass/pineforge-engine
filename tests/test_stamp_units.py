# SPDX-License-Identifier: Apache-2.0
"""The times of a price file are milliseconds. Some exchanges write microseconds, and many programs seconds. Every
reader refuses such a file, in the same words: the line, the time, the unit that it looks like and what to do. An
exchange can have changed its unit from one month to the next, and then a joined file begins with milliseconds. The
first line in the other unit is named. A file that is right is read, also one that begins beside 1970 or ahead of it,
and one that ends with the year 2099. The prices are made up.

usage: test_stamp_units.py <pineforge-run-test> <strategy library>
"""
import hashlib
from pathlib import Path
import struct
import sys
import tempfile

from test_batch_csv_read import KEY, packed
from test_open_quote import MINUTE, START, bar, differs, pf_bars, price_readers, run_json

DAY = 1440 * MINUTE
MICROSECONDS = "microseconds", "divide all times like this one by 1000"
NANOSECONDS = "nanoseconds", "divide all times like this one by 1000000"
SECONDS = "seconds", "multiply all times by 1000"
WORDS = ": timestamp {} looks like {}, and a price file has milliseconds; {}"

# When bars open, by their timeframe. START is a Monday.
OPENINGS = {
    "1": [START + k * MINUTE for k in range(8)],
    "60": [START + k * 60 * MINUTE for k in range(8)],
    "1D": [START + k * DAY for k in (0, 1, 2, 3, 4, 7, 8, 9)],
}
JOINED = OPENINGS["1"][:4] + [time * 1000 for time in OPENINGS["1"][4:]]


def rows_at(times):
    """A made bar for each of these times."""
    return [(*bar(k)[:5], time) for k, time in enumerate(times)]


def file(times):
    """Bar k stands on line k + 2."""
    return "timestamp,open,high,low,close,volume\n" + "".join(
        ",".join(map(str, (time, *prices))) + "\n" for *prices, time in rows_at(times))


def in_seconds(tf, times):
    return tf, file([time // 1000 for time in times]), 2, times[0] // 1000, *SECONDS


# The timeframe, the file, the first line in the other unit, its time and the words for it.
REFUSED = {
    "milliseconds, then microseconds": ("1", file(JOINED), 6, JOINED[4], *MICROSECONDS),
    "the same behind blank lines": ("1", file(JOINED).replace("\n", "\n\n", 2), 8, JOINED[4], *MICROSECONDS),
    "microseconds": ("1", file([time * 1000 for time in OPENINGS["1"]]), 2, START * 1000, *MICROSECONDS),
    "nanoseconds": ("1", file([time * 1_000_000 for time in OPENINGS["1"]]), 2, START * 1_000_000, *NANOSECONDS),
    **{f"seconds on {tf}": in_seconds(tf, times) for tf, times in OPENINGS.items()},
}
# Only a reader that is told the timeframe knows these.
REFUSED_IF_TOLD = {
    "seconds on 5": in_seconds("5", [START + k * 5 * MINUTE for k in range(8)]),
    "seconds, two days where the clock changes": in_seconds("1D", [START, START + 23 * 60 * MINUTE]),
    "seconds, a Thursday and the Tuesday behind a day off": in_seconds("1D", [START + 3 * DAY, START + 8 * DAY]),
    "seconds, weeks": in_seconds("1W", [START + k * 7 * DAY for k in range(8)]),
    "seconds, months": in_seconds("1M", [START + k * DAY for k in (0, 31, 60, 91, 121, 152, 182, 213)]),
}
UNTOLD = ("pineforge-run, chart", "run_json.py, chart", "run_json.py, chart, by the library", "run_strategy.py",
          "run_strategy.py without NumPy", "run_strategy.py, the file for the image")
# All of these are milliseconds.
READ = {
    "bars that begin at 1,000": ("1", [1000 + k * MINUTE for k in range(8)]),
    "bars on both sides of 1970": ("1", [(k - 4) * MINUTE for k in range(8)]),
    "days from 1 January 1968 on": ("1D", [(k - 731) * DAY for k in (0, 1, 2, 3, 4, 7, 8, 9)]),
    "the last eight minutes of 2099": ("1", [4_102_444_800_000 - k * MINUTE for k in range(8, 0, -1)]),
}


def binary(path, tf, times):
    """The same bars as a binary file of another symbol. Each closes when the next one opens."""
    bars = b"".join(packed(rows_at(times)))
    closes = struct.pack(f"<{len(times)}q", *times[1:], 2 * times[-1] - times[-2])
    path.write_bytes(bars)
    pf_bars.close_path(path).write_bytes(closes)
    pf_bars.sidecar_path(path).write_bytes(pf_bars.sidecar_bytes({
        "format": pf_bars.FORMAT, "record_size": 48, "symbol": KEY, "tf": tf, "count": len(times),
        "first_ts": times[0], "last_ts": times[-1], "sha256": hashlib.sha256(bars).hexdigest(),
        "close_sha256": hashlib.sha256(closes).hexdigest()}))


def main(runner, module, work):
    wrong = []
    for name, (tf, text, line, time, *words) in {**REFUSED, **REFUSED_IF_TOLD}.items():
        files = price_readers(runner, module, work, tf)
        files.path.write_text(text, encoding="utf-8")
        for reader, (front, code, reason, read) in {**files.readers, **files.refusing}.items():
            if name in REFUSED_IF_TOLD and reader in UNTOLD:
                continue
            if reason == "feed_not_utf8_csv":
                reason = "feed_time_out_of_range"
            wrong += differs(name, reader, read, (f"{front} line {line}" + WORDS.format(time, *words), code, reason))
    for name, (tf, times) in READ.items():
        files = price_readers(runner, module, work, tf)
        files.path.write_text(file(times), encoding="utf-8")
        for reader, (_, _, _, read) in files.readers.items():
            wrong += differs(name, reader, read, b"".join(packed(rows_at(times))))

    # A binary file has no lines, so its bars are counted.
    path = work / "feed.bin"
    hours = [time // 1000 for time in OPENINGS["60"]]

    def loaded_by_python():
        try:
            with run_json.load_bars_bin(path, feed=True) as feed:
                return bytes(feed["bars"])
        except run_json.SymbolFeedsError as error:
            return str(error), error.code, error.code_args["reason"]

    for name, tf, times, number, words in (
            ("a binary file, milliseconds, then microseconds", "1", JOINED, 5, MICROSECONDS),
            ("a binary file, seconds", "60", hours, 1, SECONDS)):
        binary(path, tf, times)
        expected = (f"binary bars: {path} bar {number}" + WORDS.format(times[number - 1], *words),
                    "symbol_feeds_refused", "feed_time_out_of_range")
        wrong += differs(name, "pineforge-run", lambda: files.loaded("feed", files.plain, path, timeframe=tf), expected)
        wrong += differs(name, "run_json.py", loaded_by_python, expected)
    assert not wrong, "\n".join(["", *wrong])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        main(*(Path(name).resolve() for name in sys.argv[1:]), Path(directory))
    print("PASS test_stamp_units")
