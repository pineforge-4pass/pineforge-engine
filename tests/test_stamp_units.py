# SPDX-License-Identifier: Apache-2.0
"""The times of a price file are milliseconds. Some exchanges write microseconds, many programs seconds, and many files
of days the day alone, as 20251201. Every reader refuses such a file, in the same words: the line, the time, what it
looks like and what to do. An exchange can have changed its unit from one month to the next, and then a joined file
begins with milliseconds. The first line in the other unit is named. A file that is right is read, also one that begins
beside 1970 or ahead of it, and one that ends with the year 2099. The prices are made up.

usage: test_stamp_units.py batch <pineforge-run-test> <strategy library>
       test_stamp_units.py live <pineforge-live> <strategy library>
"""
import hashlib
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from test_batch_csv_read import KEY, packed
from test_open_quote import CLEAN, MINUTE, START, bar, differs, pf_bars, price_readers, run_json

DAY = 1440 * MINUTE
MICROSECONDS = "microseconds", "divide all times like this one by 1000"
NANOSECONDS = "nanoseconds", "divide all times like this one by 1000000"
SECONDS = "seconds", "multiply all times by 1000"
A_DAY_ALONE = "is a date without a time, which does not say when the bar opened"

# When bars open, by their timeframe. START is a Monday.
OPENINGS = {
    **{tf: [START + k * int(tf) * MINUTE for k in range(8)] for tf in ("1", "5", "45", "60", "240")},
    "1D": [START + k * DAY for k in (0, 1, 2, 3, 4, 7, 8, 9)],
}
JOINED = OPENINGS["1"][:4] + [time * 1000 for time in OPENINGS["1"][4:]]
# When the bars of two days open where a break or the close cuts one of them short, in minutes from midnight. The bar
# behind it opens sooner than one length later. The last timeframe is longer than the hours and has one bar a day.
CUT_SHORT = {tf: [START + (day * 1440 + minute) * MINUTE for day in (0, 1) for minute in minutes] for tf, minutes in {
    "120": (-300, -180, -60, 60, 180, 300, 420, 510, 630, 750),  # 19:00 to 7:45, 8:30 to 13:20
    "240": (-540, -300, -60, 180, 525, 765),  # 15:00 to 5:00, 8:45 to 13:45
    "60": (570, 630, 690, 750, 810, 870, 930, 960),  # 9:30 to 16:00, and a closing price by itself
    "390": (570,),
}.items()}


def rows_at(times):
    """A made bar for each of these times."""
    return [(*bar(k)[:5], time) for k, time in enumerate(times)]


def file(times, names="timestamp,open,high,low,close,volume"):
    """Bar k stands on line k + 2."""
    return names + "\n" + "".join(",".join(map(str, (time, *prices))) + "\n" for *prices, time in rows_at(times))


def looks_like(time, unit, way_out):
    return f": timestamp {time} looks like {unit}, and a price file has milliseconds; {way_out}"


def in_seconds(tf, times):
    return tf, file([time // 1000 for time in times]), 2, looks_like(times[0] // 1000, *SECONDS)


# The timeframe, the file, the first line that has no time in milliseconds, and the words for it.
REFUSED = {
    "milliseconds, then microseconds": ("1", file(JOINED), 6, looks_like(JOINED[4], *MICROSECONDS)),
    "the same behind blank lines": (
        "1", file(JOINED).replace("\n", "\n\n", 2), 8, looks_like(JOINED[4], *MICROSECONDS)),
    "microseconds": ("1", file([time * 1000 for time in OPENINGS["1"]]), 2, looks_like(START * 1000, *MICROSECONDS)),
    "nanoseconds": (
        "1", file([time * 1_000_000 for time in OPENINGS["1"]]), 2, looks_like(START * 1_000_000, *NANOSECONDS)),
    **{f"seconds on {tf}": in_seconds(tf, times) for tf, times in OPENINGS.items()},
    **{f"seconds on {tf}, a bar cut short": in_seconds(tf, times) for tf, times in CUT_SHORT.items()},
    "seconds, two bars": in_seconds("60", OPENINGS["60"][:2]),
    "days without their hyphens": ("1D", file([20251201 + k for k in range(8)]), 2,
                                   f": timestamp 20251201 {A_DAY_ALONE}; write that time in milliseconds"),
    "eight digits that are no day": (
        "1D", file([20251301 + k for k in range(8)]), 2, ": timestamp 20251301 is no date, and a price file has "
        "milliseconds; write each time in milliseconds since 1970"),
}
# Only a reader that is told the timeframe knows these.
REFUSED_IF_TOLD = {
    "seconds on 7": in_seconds("7", [START + k * 7 * MINUTE for k in range(8)]),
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
    "bars that begin at 0": ("240", [k * 240 * MINUTE for k in range(8)]),
    "two bars that begin at 1,000": ("60", [1000 + k * 60 * MINUTE for k in range(2)]),
    "a bar by itself at 1,000": ("60", [1000]),
    "bars on both sides of 1970": ("1", [(k - 4) * MINUTE for k in range(8)]),
    "bars whose times have eight digits": ("1", [19_980_000 + k * MINUTE for k in range(8)]),
    "days from 1 January 1968 on": ("1D", [(k - 731) * DAY for k in (0, 1, 2, 3, 4, 7, 8, 9)]),
    "the last eight minutes of 2099": ("1", [4_102_444_800_000 - k * MINUTE for k in range(8, 0, -1)]),
}
# The first cells of a column `time`, as TradingView writes it, and why the first one gives no open time.
THEIRS = "time,open,high,low,close,Volume"
NO_TIME = {
    "a day": ([f"2025-12-0{k + 1}" for k in range(8)], A_DAY_ALONE),
    "the same day without its hyphens": ([f"2025120{k + 1}" for k in range(8)], A_DAY_ALONE),
    "eight digits that are no day": ([f"2025130{k + 1}" for k in range(8)], "is no date, and no whole minute either"),
}
# The cells of such a column, and the same times in milliseconds. In August 1970 the seconds of a day's opening have
# eight digits and begin as a year does. A blank in place of the T is how pandas writes a date.
AUGUST_1970 = [((218 + k) * DAY + 870 * MINUTE) // 1000 for k in range(8)]
THEIR_TIMES = {
    "seconds of August 1970": (AUGUST_1970, [second * 1000 for second in AUGUST_1970]),
    "a blank in place of the T": ([f"2024-01-01 08:0{k}:00+08:00" for k in range(8)], OPENINGS["1"]),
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


def batch(runner, module, work):
    wrong = []
    for name, (tf, text, line, why) in {**REFUSED, **REFUSED_IF_TOLD}.items():
        files = price_readers(runner, module, work, tf)
        files.path.write_text(text, encoding="utf-8")
        for reader, (front, code, reason, read) in {**files.readers, **files.refusing}.items():
            if name in REFUSED_IF_TOLD and reader in UNTOLD:
                continue
            if reason == "feed_not_utf8_csv":
                reason = "feed_time_out_of_range"
            wrong += differs(name, reader, read, (f"{front} line {line}{why}", code, reason))
    for name, (tf, times) in READ.items():
        files = price_readers(runner, module, work, tf)
        files.path.write_text(file(times), encoding="utf-8")
        for reader, (_, _, _, read) in files.readers.items():
            wrong += differs(name, reader, read, b"".join(packed(rows_at(times))))

    # A column `time` holds seconds or dates. run_json.py turns no such file into a binary one.
    files = price_readers(runner, module, work)
    readers = {reader: parts for reader, parts in files.readers.items() if "run_json.py csv2bin" not in reader}
    for name, (cells, why) in NO_TIME.items():
        files.path.write_text(file(cells, THEIRS), encoding="utf-8")
        for reader, (front, code, reason, read) in {**readers, **files.refusing}.items():
            if reason == "feed_not_utf8_csv":
                reason = "feed_value_not_number"
            got = f", got {cells[0]!r}" if reader.startswith("run_strategy.py") else ""
            wrong += differs(f"time holds {name}", reader, read, (
                f"{front} line 2: time {why}; export the file with UNIX timestamp{got}", code, reason))
    for name, (cells, times) in THEIR_TIMES.items():
        files.path.write_text(file(cells, THEIRS), encoding="utf-8")
        for reader, (_, _, _, read) in readers.items():
            wrong += differs(f"time holds {name}", reader, read, b"".join(packed(rows_at(times))))

    # A binary file has no lines, so its bars are counted.
    path = work / "feed.bin"

    def loaded_by_python():
        try:
            with run_json.load_bars_bin(path, feed=True) as feed:
                return bytes(feed["bars"])
        except run_json.SymbolFeedsError as error:
            return str(error), error.code, error.code_args["reason"]

    for name, tf, times, number, why in (
            ("milliseconds, then microseconds", "1", JOINED, 5, looks_like(JOINED[4], *MICROSECONDS)),
            ("seconds", "60", [time // 1000 for time in OPENINGS["60"]], 1, looks_like(START // 1000, *SECONDS)),
            ("days", "1D", [20251201 + k for k in range(8)], 1, REFUSED["days without their hyphens"][3])):
        binary(path, tf, times)
        expected = f"binary bars: {path} bar {number}{why}", "symbol_feeds_refused", "feed_time_out_of_range"
        for reader, read in (("pineforge-run", lambda: files.loaded("feed", files.plain, path, timeframe=tf)),
                             ("run_json.py", loaded_by_python)):
            wrong += differs(f"a binary file, {name}", reader, read, expected)
    assert not wrong, "\n".join(["", *wrong])


def live(runner, strategy, work):
    """The history of a live run. It may have a byte order mark in front of its names."""
    path, feed = work / "history.csv", work / "feed.jsonl"
    feed.write_text("", encoding="utf-8")
    right = "a byte order mark in front of the names", "\ufeff" + file(OPENINGS["1"]), None
    for number, (name, text, says) in enumerate((right, *(
            (name, REFUSED[name][1], f"pineforge-live: warmup line {REFUSED[name][2]}{REFUSED[name][3]}") for name in (
                "milliseconds, then microseconds", "seconds on 1", "seconds on 240, a bar cut short",
                "days without their hyphens", "eight digits that are no day")))):
        path.write_text(text, encoding="utf-8")
        ledger = work / f"{number}.sqlite3"
        result = subprocess.run([
            runner, "run", "--strategy", strategy, "--warmup", path, "--mode", "bars", "--ledger", ledger,
            "--webhook-url", "http://127.0.0.1:1/unused", "--allow-insecure-http", "--feed", feed,
            "--script-tf", "1", "--symbol", "TEST:MADE"], capture_output=True, text=True, env=CLEAN)
        assert (result.returncode, ledger.exists()) == ((1, False) if says else (0, True)), (name, result)
        assert not says or result.stderr.splitlines()[-1] == says, (name, result.stderr)


if __name__ == "__main__":
    case, program, library = sys.argv[1], *(Path(name).resolve() for name in sys.argv[2:])
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        {"batch": batch, "live": live}[case](program, library, Path(directory))
    print(f"PASS test_stamp_units {case}")
