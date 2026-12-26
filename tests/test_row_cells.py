# SPDX-License-Identifier: Apache-2.0
"""A row of a price file has a cell for each name of its header. A download that broke off ends in the middle of a row,
and half a number would be the last close. A comma too many moves the prices into other columns. So every reader refuses
such a file, in the same words: the first such line, its cells and the header's names. 1.16.0 refused a file that was
cut off in its last price, and 2.0.0 took it: keep it out.

usage: test_row_cells.py batch <pineforge-run-test> <strategy library>
       test_row_cells.py live <pineforge-live> <strategy library>
"""
import math
from pathlib import Path
import subprocess
import sys
import tempfile

from test_batch_csv_read import packed
from test_open_quote import CLEAN, MINUTE, bar, differs, price_readers

OURS, THEIRS = "timestamp,open,high,low,close,volume", "time,open,high,low,close,Volume"
WORDS = " line {} has {} cell{} and the header has {} names: {}"
CUT = "the file ends in the middle of a row, or a comma is missing"
SHORT, LONG = "a comma is missing", "a column has no name, or there is a comma too many, as in 1,234.50"


def line(k, names=OURS):
    """Bar k, which stands on line k + 2."""
    *prices, volume, stamp = bar(k)
    return ",".join(map(str, (stamp if names.startswith("timestamp") else stamp // 1000, *prices, volume)))


def file(changed=(), names=OURS, more="", count=8, end="\n"):
    """The names and so many bars. `more` stands behind each bar, and `changed` has other lines by their numbers."""
    lines = [names, *(line(k, names) + more for k in range(count))]
    for number, text in dict(changed).items():
        lines[number - 1] = text
    return "".join(text + end for text in lines)


def without(cells, k, names=OURS):
    """Bar k without its last cells."""
    return ",".join(line(k, names).split(",")[:-cells])


HALF = line(7).rsplit(",", 1)[0][:-2]  # its close is half a number
# The file, the first line that is wrong, its cells, the names, and why.
REFUSED = {
    "cut off in the last price": (file()[:-len(line(7)) - 1] + HALF, 9, 5, 6, CUT),
    "cut off in the last price, line ends behind it": (file({9: HALF}) + "\n\r\n", 9, 5, 6, CUT),
    "cut off in the last price of a long file": (
        file(count=8000)[:-len(line(7999)) - 1] + without(1, 7999)[:-2], 8001, 5, 6, CUT),
    "cut off behind the last time": (file({9: without(5, 7)})[:-1], 9, 1, 6, CUT),
    "no last cell in a row in the middle": (file({5: without(1, 3)}), 5, 5, 6, SHORT),
    "no last cell in a row of a long file": (file({5002: without(1, 5000)}, count=8000), 5002, 5, 6, SHORT),
    "no last cell, and lines that end with a carriage return": (file({5: without(1, 3)}, end="\r"), 5, 5, 6, SHORT),
    "no cell in a column that nobody reads": (
        file({5: line(3)}, OURS + ",note", ",thin"), 5, 6, 7, SHORT),
    "a comma in marks, and a cell missing behind it": (
        file({5: line(3) + ',"a,b"'}, OURS + ",note,more", ",x,y"), 5, 7, 8, SHORT),
    "the volume in the first row alone": (file({k + 2: without(1, k) for k in range(1, 8)}), 3, 5, 6, SHORT),
    "a comma for the thousands": (file({5: line(3).replace(",1", ",1,", 1)}), 5, 7, 6, LONG),
    "a comma for the thousands in each row": (
        file({k + 2: line(k).replace(",1", ",1,", 1) for k in range(8)}), 2, 7, 6, LONG),
    "a comma for the thousands beside a column that nobody reads": (
        file({5: line(3).replace(",1", ",1,", 1) + ",x"}, OURS + ",note", ",x"), 5, 8, 7, LONG),
    "a word behind an empty cell": (file({5: line(3) + ",,late"}), 5, 8, 6, LONG),
    "six names over seven columns": (file(more=",0.25"), 2, 7, 6, LONG),
    "TradingView's file, cut off in the last price": (
        file(names=THEIRS)[:-len(line(7, THEIRS)) - 1] + without(1, 7, THEIRS)[:-2], 9, 5, 6, CUT),
}
# The first line without the volume is named, once a row shows that the file has one.
LATE_VOLUME = {
    "the volume in the last row alone": (file({k + 2: without(1, k) for k in range(7)}), 2, 5, 6, SHORT),
}
# All of these have the same eight bars.
READ = {
    "a comma behind each row": file(more=","),
    "a comma behind one row": file({5: line(3) + ","}),
    "commas and spaces behind each row": file(more=", ,,"),
    "a comma behind the names and each row": file(names=OURS + ",", more=","),
    "commas behind the names alone": file(names=OURS + ",,"),
    "a comma in marks in a column that nobody reads": file({5: line(3) + ',"a,b"'}, OURS + ",note", ",x"),
    "all cells in marks": file({k + 2: ",".join(f'"{cell}"' for cell in line(k).split(",")) for k in range(8)}),
    "empty lines between the rows and at the end": file(end="\n\n") + "\r\n\n",
    "no line end behind the last row": file()[:-1],
    "TradingView's file with a comma behind each row": file(names=THEIRS, more=","),
}
NO_VOLUME = {
    "the volume in no row": file({k + 2: without(1, k) for k in range(8)}),
    "the volume in no row of TradingView's file": file({k + 2: without(1, k, THEIRS) for k in range(8)}, THEIRS),
}


def words(number, cells, names, why):
    return WORDS.format(number, cells, "s" * (cells != 1), names, why)


def batch(runner, module, work):
    files, wrong = price_readers(runner, module, work), []
    bars = b"".join(packed(map(bar, range(8))))
    no_volume = b"".join(packed((*bar(k)[:4], math.nan, bar(k)[5]) for k in range(8)))

    def knows(reader, text):  # run_json.py turns no file of TradingView's into a binary one
        return text.startswith("timestamp") or not reader.startswith("run_json.py csv2bin")

    for name, (text, *place) in {**REFUSED, **LATE_VOLUME}.items():
        files.path.write_bytes(text.encode())
        for reader, (front, code, reason, read) in {**files.readers, **files.refusing}.items():
            if knows(reader, text):
                wrong += differs(name, reader, read, (front + words(*place), code, reason))
    for expected, texts in (bars, READ), (no_volume, NO_VOLUME):
        for name, text in texts.items():
            files.path.write_bytes(text.encode())
            for reader, (_, _, _, read) in files.readers.items():
                if knows(reader, text):
                    wrong += differs(name, reader, read, expected)
    # Each row of another symbol's file with closing times has one, or an empty cell for it.
    front, code, reason, read = files.readers["pineforge-run, another symbol"]
    for name, last, expected in (("closing times, one empty", ",", bars), ("closing times, one missing", "", (
            front + words(5, 6, 7, SHORT), code, reason))):
        closes = {k + 2: f"{line(k)},{bar(k)[5] + MINUTE}" for k in range(8)}
        files.path.write_text(file({**closes, 5: line(3) + last}, OURS + ",time_close"), encoding="utf-8")
        wrong += differs(name, "pineforge-run, another symbol", read, expected)
    assert not wrong, "\n".join(["", *wrong])


def live(runner, strategy, work):
    """The history of a live run takes neither more cells nor fewer."""
    path, feed, ledger = work / "history.csv", work / "feed.jsonl", work / "ledger.sqlite3"
    feed.write_text("", encoding="utf-8")
    for name in ("cut off in the last price", "no last cell in a row in the middle", "a comma for the thousands"):
        text, *place = REFUSED[name]
        path.write_bytes(text.encode())
        result = subprocess.run([
            runner, "run", "--strategy", strategy, "--warmup", path, "--mode", "bars", "--ledger", ledger,
            "--webhook-url", "http://127.0.0.1:1/unused", "--allow-insecure-http", "--feed", feed,
            "--script-tf", "1", "--symbol", "TEST:MADE"], capture_output=True, text=True, env=CLEAN)
        assert result.returncode == 1 and not ledger.exists(), (name, result)
        assert result.stderr.splitlines()[-1] == "pineforge-live: warmup" + words(*place), (name, result.stderr)


if __name__ == "__main__":
    case, program, library = sys.argv[1], *(Path(name).resolve() for name in sys.argv[2:])
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        {"batch": batch, "live": live}[case](program, library, Path(directory))
    print(f"PASS test_row_cells {case}")
