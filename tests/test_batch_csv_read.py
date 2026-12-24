# SPDX-License-Identifier: Apache-2.0
"""What the batch runner reads from a CSV of bars: its rows, sums and refusals."""
import hashlib
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

from test_batch_aux_security import FEED, FRAME, HEADER, MINUTE, START, invoke
from test_csv_read_memory import native_peak, piped, write

KEY = "TEST:OTHER"
PIECE = 65536
GOOD = "1000,1,2,0.5,1.5,3\n"
NEXT = "61000,1.5,2.5,1,2,4\n"
FIRST = (1, 2, 0.5, 1.5, 3, 1000)
SECOND = (1.5, 2.5, 1, 2, 4, 61000)
# The same rows of a market without volume.
UNKNOWN = [(*row[:4], math.nan, row[5]) for row in (FIRST, SECOND)]
NO_VOLUME = {
    "no volume": HEADER + "1000,1,2,0.5,1.5,\n61000,1.5,2.5,1,2, \n",
    "no volume column": "timestamp,open,high,low,close\n1000,1,2,0.5,1.5\n61000,1.5,2.5,1,2\n",
}


def packed(rows):
    return [struct.pack("<5dq", *row) for row in rows]


def with_close(rows):
    """The rows of another symbol's one-minute feed, each with its close time."""
    return [bar + struct.pack("<q", row[5] + MINUTE) for bar, row in zip(packed(rows), rows)]


def load(runner, work, chart, feed=None):
    """Read the files in the runner's load-only mode: its result and the rows it holds."""
    options = []
    if feed is not None:
        index = work / "index.json"
        index.write_text(json.dumps({"symbols": {KEY: {"feeds": {"1": str(feed)}}}}),
                         encoding="utf-8")
        options = ["--symbol-feeds", index]
    env = {key: value for key, value in os.environ.items()
           if not key.startswith(("PINEFORGE_", "PF_"))}
    rows = {"chart": [], "feed": []}
    with (work / "rows.txt").open("w+b") as trace:
        env.update(PF_BATCH_TEST_LOAD="1", PF_BATCH_DIAGNOSTIC_FD=str(trace.fileno()))
        result = subprocess.run([runner, "--so", "unused", "--ohlcv", chart, *options,
                                 "--spill-dir", work], capture_output=True, env=env,
                                pass_fds=[trace.fileno()])
        trace.seek(0)
        for line in trace.read().decode("ascii").splitlines():
            kind, what, _, *fields = line.split(" ")
            if what == "bar":
                close = b"".join(struct.pack("<q", int(cell)) for cell in fields[2:])
                rows[kind].append(bytes.fromhex(fields[1]) + close)
            elif what == "total":
                rows[kind + " sum"] = fields[0]
    return result, rows


def read(runner, work, chart, feed=None):
    result, rows = load(runner, work, chart, feed)
    if result.returncode:
        raise AssertionError(f"NOT COMPARED: {result.returncode} {result.stdout!r} {result.stderr!r}")
    return rows


def refusal(runner, work, chart, feed=None):
    result, _ = load(runner, work, chart, feed)
    assert result.returncode == 1, (result.returncode, result.stdout, result.stderr)
    record = json.loads(result.stdout)
    return record["error"], record["code"], record["args"]["reason"]


def rows(runner, work):
    """Spellings of the same two rows."""
    path, plain = work / "odd.csv", work / "plain.csv"
    plain.write_text(HEADER + GOOD, encoding="utf-8")
    both = {
        "plain": HEADER + GOOD + NEXT,
        "no end behind the last row": HEADER + GOOD + NEXT[:-1],
        "line ends of two bytes": (HEADER + GOOD + NEXT).replace("\n", "\r\n"),
        "line ends of the other byte": (HEADER + GOOD + NEXT).replace("\n", "\r"),
        "blank lines": HEADER + "\n" + GOOD + "\r\n\n" + NEXT + "\n\r\n",
        "quoted cells": '"timestamp",open,high,"low",close,volume\n'
                        '"1000","1",2,"0.5",1.5,"3"\n61000,1.5,"2.5",1,"2",4\n',
        "spaces, a sign and digit separators":
            HEADER + " 1_000 , +1,2 ,\t0.5,1.5,3\n61000,1.5,2.5,1,2,0_4\n",
        "cells behind the last column": HEADER + "1000,1,2,0.5,1.5,3,x,\n" + NEXT,
        "another order, and a column of any text":
            "note,volume,close,low,high,open,timestamp\n"
            '"a ""b"",\r\nc",3,1.5,0.5,2,1,1000\n,4,2,1,2.5,1.5,61000\n',
        "a column named twice": "open," + HEADER + "9," + GOOD + "9," + NEXT,
    }
    for name, text in both.items():
        path.write_bytes(text.encode())
        got = read(runner, work, path, path)
        assert got["chart"] == packed([FIRST, SECOND]), (name, got)
        assert got["feed"] == with_close([FIRST, SECOND]), (name, got)
    for name, text in (*NO_VOLUME.items(), ("no volume on the chart", (
            "time,open,high,low,close\n1,1,2,0.5,1.5\n61,1.5,2.5,1,2\n"))):
        path.write_bytes(text.encode())
        got = read(runner, work, path, path)
        assert got["chart"] == packed(UNKNOWN), (name, got)
        assert got["feed"] == with_close(UNKNOWN), (name, got)
    for name, text, expected in (
            ("a mark at the start", "\ufeff" + HEADER + GOOD + NEXT, with_close([FIRST, SECOND])),
            ("close times", "time_close," + HEADER + "31000," + GOOD + "," + NEXT,
             [packed([FIRST])[0] + struct.pack("<q", 31000), with_close([SECOND])[0]])):
        path.write_bytes(text.encode())
        got = read(runner, work, plain, path)["feed"]
        assert got == expected, (name, got)
    # TradingView's price file: `time` in seconds or as dates, `Volume` with a capital and two
    # further columns. Each gives the bars and the sum of the same file written our way.
    theirs = "time,open,high,low,close,Volume,Volume MA,note\n"
    seconds = theirs + "1710053940,1,2,0.5,1.5,3,,x\n1710054000,1.5,2.5,1,2,4,3.5,y\n"
    dates = (theirs + "2024-03-10T01:59:00-05:00,1,2,0.5,1.5,3,,x\n"  # the clock changes here
             "2024-03-10T03:00:00-04:00,1.5,2.5,1,2,4,3.5,y\n")
    path.write_bytes((HEADER + "1710053940000,1,2,0.5,1.5,3\n"
                      "1710054000000,1.5,2.5,1,2,4\n").encode())
    ours = read(runner, work, path, path)
    assert ours["chart"] == packed([(*FIRST[:5], 1710053940000), (*SECOND[:5], 1710054000000)]), ours
    assert ours["chart sum"] and ours["feed sum"], "NOT COMPARED: no sums"
    for name, text in (
            ("seconds", seconds),
            ("dates with an offset", dates),
            ("dates in UTC and ahead of it", dates.replace("01:59:00-05:00", "06:59:00Z")
                                                  .replace("03:00:00-04:00", "12:30:00+05:30")),
            ("a mark at the start", "\ufeff" + seconds),
            ("our names go first, then the last", "time,open,Open,HIGH,low,close,Volume,VOLUME\n"
                                                  "1710053940,1,9,2,0.5,1.5,9,3\n"
                                                  "1710054000,1.5,9,2.5,1,2,9,4\n")):
        path.write_bytes(text.encode())
        got = read(runner, work, path, path)
        assert got == ours, (name, got)


def border(runner, work):
    """The end of a piece may fall on any byte of a row, and changes neither rows nor lines."""
    head = "timestamp,open,high,low,close,volume,note\n"
    count = 2000
    stamps = [1000 + i * MINUTE for i in range(count + 3)]
    filler = [f"{stamp},1,2,0.5,1.5,3," for stamp in stamps[:count]]
    # A row over two lines, a blank line, and a row with other line ends.
    stretch = (f'{stamps[count]},"1",2,0.5,1.5,3,"a ""b"",\r\nc"\r\n\r\n'
               f'{stamps[count + 1]},1.5,"2.5",1,2,4,\n')
    expected = ([(1, 2, 0.5, 1.5, 3, stamp) for stamp in stamps[:count + 1]]
                + [(1.5, 2.5, 1, 2, 4, stamps[count + 1]), (1, 2, 0.5, 1.5, 3, stamps[count + 2])])
    plain = len(head) + sum(len(row) + 1 for row in filler)
    path = work / "border.csv"
    for inside in range(len(stretch) + 2):
        note = "x" * (PIECE - inside - plain)
        text = head + filler[0] + note + "\n" + "\n".join(filler[1:]) + "\n"
        assert len(text) == PIECE - inside, "NOT COMPARED: the piece ends elsewhere"
        path.write_bytes((text + stretch + f"{stamps[count + 2]},1,2,0.5,1.5,3,\n").encode())
        got = read(runner, work, path, path)
        assert got["chart"] == packed(expected), f"byte {inside} of the stretch"
        assert got["feed"] == with_close(expected), f"byte {inside} of the stretch"
        text += stretch + f"{stamps[count + 2]},x,2,0.5,1.5,3,\n"
        path.write_bytes(text.encode())
        line = text.count("\n")
        assert refusal(runner, work, path) == (
            f"--ohlcv: {path} line {line}: not a number", "chart_bars_unreadable", "value")


def refusals(runner, work):
    path, plain, absent = work / "odd.csv", work / "plain.csv", work / "absent.csv"
    plain.write_text(HEADER + GOOD, encoding="utf-8")
    chart = {
        "a missing column": (
            "timestamp,open,high,low,volume\n1000,1,2,0.5,3\n", ": no column close", "columns"),
        "a bad cell before the missing column": (
            "timestamp,open,high,low,volume\n1000,x,2,0.5,3\n", " line 2: not a number", "value"),
        "a mark at the start": ("\ufeff" + HEADER + GOOD, ": no column timestamp", "columns"),
        "a time with a fraction": (HEADER + GOOD + "61000.5,1,2,0.5,1.5,3\n",
                                   " line 3: not a number", "value"),
        "a time beyond 64 bits": (HEADER + "9223372036854775808,1,2,0.5,1.5,3\n",
                                  " line 2: not a number", "value"),
        "a short row behind blank lines and a cell of two lines": (
            HEADER + '\n\r\n"1000\n",1,2,0.5,1.5,3\n61000,1\n', " line 6: not a number", "value"),
        "a date without a time": (
            "time,open,high,low,close,Volume\n2024-01-02,1,2,0.5,1.5,3\n",
            " line 2: time is a date without a time, which does not say when the bar opened; "
            "export the file with UNIX timestamp", "value"),
        "milliseconds under the name time": (
            "time,open,high,low,close,Volume\n1710053940000,1,2,0.5,1.5,3\n",
            " line 2: a column named time holds seconds; milliseconds belong in a column named "
            "timestamp", "value"),
        "a date without an offset": (
            "time,open,high,low,close,Volume\n2024-01-02T09:30:00,1,2,0.5,1.5,3\n",
            " line 2: time is not a date with a time and an offset, such as "
            "2024-01-02T09:30:00-05:00", "value"),
        "a date behind seconds": (
            "time,open,high,low,close,Volume\n1710053940,1,2,0.5,1.5,3\n"
            "2024-03-10T03:00:00-04:00,1,2,0.5,1.5,3\n",
            " line 3: time is not whole seconds, as in the first row", "value"),
    }
    for name, (text, error, reason) in chart.items():
        path.write_bytes(text.encode())
        got = refusal(runner, work, path)
        assert got == (f"--ohlcv: {path}{error}", "chart_bars_unreadable", reason), (name, got)
    for place, error in ((absent, "No such file or directory"), (work, "Is a directory")):
        got = refusal(runner, work, place)
        assert got == (f"--ohlcv: {place}: {error}", "chart_bars_unreadable", "io"), got
    feed = {
        "a missing column": ("timestamp,open,low,close\n1000,1,0.5,1.5\n",
                             "no column high", "feed_columns_missing"),
        "a bad price": (HEADER + "1000,x,2,0.5,1.5,3\n",
                        f"--symbol-feeds: {path} line 2: not a number", "feed_value_not_number"),
        "a negative volume": (HEADER + "1000,1,2,0.5,1.5,-3\n",
                              f"--symbol-feeds: {KEY}: invalid auxiliary row", "feed_value_invalid"),
        "a time out of range": (HEADER + "9007199254740992,1,2,0.5,1.5,3\n",
                                f"--symbol-feeds: {KEY}: invalid auxiliary row",
                                "feed_time_out_of_range"),
        "a close out of range": ("time_close," + HEADER + "9007199254740992," + GOOD,
                                 f"--symbol-feeds: {KEY}: invalid close", "feed_time_out_of_range"),
        "the same time twice": (HEADER + GOOD + GOOD,
                                "timestamps must increase", "feed_not_increasing"),
        "a close behind the next row": (HEADER + GOOD + "1500,1,2,0.5,1.5,3\n",
                                        "invalid close time", "feed_close_time_invalid"),
        "a bad price behind rows in the wrong order": (
            HEADER + NEXT + GOOD + "121000,x,2,0.5,1.5,3\n",
            f"--symbol-feeds: {path} line 4: not a number", "feed_value_not_number"),
        "a date without a time": (
            "time,open,high,low,close\n2024-01-02,1,2,0.5,1.5\n",
            f"--symbol-feeds: {path} line 2: time is a date without a time, which does not say "
            "when the bar opened; export the file with UNIX timestamp", "feed_value_not_number"),
    }
    for name, (text, error, reason) in feed.items():
        path.write_bytes(text.encode())
        got = refusal(runner, work, plain, path)
        assert got == (error, "symbol_feeds_refused", reason), (name, got)
    got = refusal(runner, work, plain, absent)
    assert got == (f"--symbol-feeds: {KEY}: {absent}: No such file or directory",
                   "symbol_feeds_refused", "feed_unreadable"), got


def pipe(runner, work):
    """A chart can come through a pipe; a refusal still lets its writer finish."""
    body = "".join(f"{1000 + i * MINUTE},1,2,0.5,1.5,{i}\n" for i in range(5000))
    good, bad = work / "good.csv", work / "bad.csv"
    good.write_text(HEADER + body, encoding="utf-8")
    assert good.stat().st_size > PIECE, "NOT COMPARED: the text fits the pipe"
    with piped(good) as source:
        got = read(runner, work, source)["chart"]
    assert got == packed([(1, 2, 0.5, 1.5, i, 1000 + i * MINUTE) for i in range(5000)])
    bad.write_text(HEADER + "500,x,2,0.5,1.5,3\n" + body, encoding="utf-8")
    with piped(bad) as source:
        got = refusal(runner, work, source)
    assert got == (f"--ohlcv: {source} line 2: not a number", "chart_bars_unreadable", "value"), got


def sums(runner, work, module):
    """The report's sums cover the whole of files that take several pieces."""
    chart, feed, index = work / "chart.csv", work / "feed.csv", work / "index.json"
    chart.write_text(HEADER + "".join(f"{START + i * 5 * MINUTE},100,101,99,100,1\n"
                                      for i in range(1500)), encoding="utf-8")
    bars = [(7, 7.5, 6.5, 7 + i % 4 / 8, i % 9, START + i * MINUTE) for i in range(7500)]
    feed.write_text(HEADER + "".join(f'{t},{o},"{h}",{l},{c},{v}\r\n' for o, h, l, c, v, t in bars),
                    encoding="utf-8-sig")
    assert feed.stat().st_size > 3 * PIECE, "NOT COMPARED: the file takes too few pieces"
    index.write_text(json.dumps({"symbols": {KEY: {"feeds": {"1": str(feed)}}}}), encoding="utf-8")
    applied = json.loads(invoke([
        runner, "--so", module, "--ohlcv", chart, "--input-tf", "5", "--script-tf", "5",
        "--spill-dir", work, FEED, feed, FRAME, "1", "--symbol-feeds", index], 0))["applied_runtime"]
    values = hashlib.sha256(b"pineforge:ohlcv:barc-le:v1\0" + b"".join(packed(bars)))
    assert applied["aux_security_feed"] == {
        "input_tf": "1", "source_file_sha256": hashlib.sha256(feed.read_bytes()).hexdigest(),
        "source_values_sha256": values.hexdigest()}
    values = hashlib.sha256(b"pineforge:symbol-feed:barc-close-le:v1\0" + b"".join(with_close(bars)))
    assert applied["symbol_feeds"]["symbols"][KEY]["feeds"]["1"] == {
        "bars": len(bars), "source_values_sha256": values.hexdigest(),
        "first_ts": bars[0][5], "last_ts": bars[-1][5]}


def notes(runner, work, module):
    """The report says once that no bar of the chart has a volume."""
    chart, feed = work / "chart.csv", work / "feed.csv"
    feed.write_text(HEADER + "".join(f"{START + i * MINUTE},7,7,7,7,1\n" for i in range(30)),
                    encoding="utf-8")
    opens = [START + i * 5 * MINUTE for i in range(6)]
    note = ("the chart's file has no volume; volume is na on every bar. "
            "TradingView writes it only when the volume is shown on the chart.")
    for name, text, expected in (
            ("a volume on the last bar", HEADER + "".join(
                f"{at},100,101,99,100,{1 if at == opens[-1] else ''}\n" for at in opens), None),
            ("no volume on the chart", "time,open,high,low,close\n" + "".join(
                f"{at // 1000},100,101,99,100\n" for at in opens), [note])):
        chart.write_text(text, encoding="utf-8")
        found = json.loads(invoke([
            runner, "--so", module, "--ohlcv", chart, "--input-tf", "5", "--script-tf", "5",
            "--spill-dir", work, FEED, feed, FRAME, "1"], 0))["diagnostics"]
        assert found.get("notes") == expected, (name, found)


def once(runner, work):
    """A run without a memory limit gets every byte of a file of bars one time."""
    def bytes_read(pid):
        name, count = Path(f"/proc/{pid}/io").read_text().split()[:2]
        assert name == "rchar:", "NOT COMPARED: the system doesn't count the bytes"
        return int(count)

    path = work / "bars.csv"
    write(path, 100_000)
    for road in ("native_chart", "native_symbol"):
        passes = native_peak(road, path, runner, work, bytes_read) / path.stat().st_size
        assert 1 <= passes < 1.1, f"{road}: the file is read {passes:.2f} times"


if __name__ == "__main__":
    case, runner, module = sys.argv[1], *map(Path, sys.argv[2:])
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        work = Path(directory)
        if case in ("sums", "notes"):
            {"sums": sums, "notes": notes}[case](runner, work, module)
        else:
            {"rows": rows, "border": border, "refusals": refusals, "pipe": pipe,
             "once": once}[case](runner, work)
