# SPDX-License-Identifier: Apache-2.0
"""Several columns of a price file can answer to one name, as two joined tables give them. Every reader refuses the file
if they differ in a row, in the same words: the name, both columns and the first line in which they do. If they say the
same in every row, the file is read.

usage: test_twin_columns.py <pineforge-run-test> <strategy library>
"""
from pathlib import Path
import sys
import tempfile

from test_batch_csv_read import KEY, packed
from test_open_quote import MINUTE, START, bar, differs, price_readers

OURS, THEIRS = "timestamp,open,high,low,close,volume", "time,open,high,low,close,Volume"
WORDS = " line {}: columns {} and {} are both read as {}, and they differ here; take one of them out or rename it"


def file(names, more):
    """The names and eight bars, each with the cells behind it that `more` makes of its number and its row. Bar k
    stands on line k + 2."""
    lines = [names]
    for k in range(8):
        *prices, volume, stamp = bar(k)
        row = (stamp if names.startswith("timestamp") else stamp // 1000, *prices, volume)
        lines.append(",".join(map(str, (*row, *more(k, row)))))
    return "".join(line + "\n" for line in lines)


# Where the columns part: the file, the line, the two columns and the name.
APART = {
    "two closes": (file(OURS + ",close", lambda k, row: [row[4] + (k == 1)]), 3, 5, 7, "close"),
    "the third of three closes": (
        file(OURS + ",close,note,close", lambda k, row: [row[4], "x", row[4] + (k == 5)]), 7, 5, 9, "close"),
    "a close that is missing in one of two joined tables": (
        file(OURS + ",close", lambda k, row: ["" if k == 3 else row[4]]), 5, 5, 7, "close"),
    "a word beside a volume": (
        file(OURS + ",volume", lambda k, row: ["none" if k == 6 else row[5]]), 8, 6, 7, "volume"),
    "two times, one millisecond apart": (
        file(OURS + ",timestamp", lambda k, row: [row[0] + (k == 2)]), 4, 1, 7, "timestamp"),
    "two whole tables side by side": (
        file(OURS + "," + OURS, lambda k, row: [row[0] + 1, *(price + 7 for price in row[1:])]), 2, 2, 8, "open"),
    "two closing times": (
        file(OURS + ",time_close,time_close", lambda k, row: [row[0] + MINUTE, row[0] + MINUTE + (k == 4)]),
        6, 7, 8, "time_close"),
    "TradingView's volume in two spellings": (
        file(THEIRS + ",VOLUME", lambda k, row: [row[5] + (k == 1)]), 3, 6, 7, "volume"),
    "TradingView's time twice": (
        file(THEIRS + ",time", lambda k, row: [row[0] + 60 * (k == 3)]), 5, 1, 7, "time"),
    "TradingView's close twice beside a line named Close": (
        file(THEIRS + ",Close,close", lambda k, row: [1, row[4] + (k == 1)]), 3, 5, 8, "close"),
}
# Nothing parts here, or nobody reads it. All of these files have the same eight bars.
ALIKE = {
    "two closes": file(OURS + ",close", lambda k, row: [row[4]]),
    "two closes, one with a point and spaces": file(OURS + ",close", lambda k, row: [f" {row[4]}.0 "]),
    "two times": file(OURS + ",timestamp", lambda k, row: [row[0]]),
    "a time beside the timestamp": file(OURS + ",time", lambda k, row: ["noon"]),
    "our names in other capitals": file(OURS + ",Close,VOLUME", lambda k, row: [1, 2]),
    "TradingView's volume in two spellings": file(THEIRS + ",VOLUME", lambda k, row: [row[5]]),
    "TradingView's lines with the names of prices": file(THEIRS + ",Close,OPEN", lambda k, row: [1, 2]),
    "TradingView's ten lines with one name": file(THEIRS + ",Plot" * 10, lambda k, row: range(10)),
}


def main(runner, module, work):
    files, wrong = price_readers(runner, module, work), []
    path, plain, bars = files.path, files.plain, b"".join(packed(map(bar, range(8))))

    def knows(reader, text):  # run_json.py turns no file of TradingView's into a binary one
        return text.startswith("timestamp") or not reader.startswith("run_json.py csv2bin")

    for name, (text, *place) in APART.items():
        path.write_text(text, encoding="utf-8")
        for reader, (front, code, reason, read) in {**files.readers, **files.refusing}.items():
            if knows(reader, text):
                wrong += differs(f"apart: {name}", reader, read, (front + WORDS.format(*place), code, reason))
    for name, text in ALIKE.items():
        path.write_text(text, encoding="utf-8")
        for reader, (_, _, _, read) in files.readers.items():
            if knows(reader, text):
                wrong += differs(f"alike: {name}", reader, read, bars)

    # The columns that the list of feeds names, and those of a recorded series.
    def extras():
        entry = {"feeds": {"1": str(path)}, "extras": {"1": ["delta"]}}
        return files.loaded("feed", plain, plain, symbols={KEY: entry})

    def recorded():
        return files.loaded("feed", plain, plain, recorded=[{"key": "score", "file": str(path)}])

    for part in (0, 1):
        path.write_text(file(OURS + ",delta,delta", lambda k, row: [k, k + part * (k == 2)]), encoding="utf-8")
        wrong += differs("two deltas", "pineforge-run, columns of a feed", extras, (
            f"--symbol-feeds: feed {KEY}@1 ({path})" + WORDS.format(4, 7, 8, "delta"), *files.feed) if part else bars)
        path.write_text("chart_open_ms,value,value\n" + "".join(
            f"{START + k * MINUTE},{k},{k + part * (k == 1)}\n" for k in range(4)), encoding="utf-8")
        wrong += differs("two values", "pineforge-run, a recorded series", recorded, (
            f"--symbol-feeds: recorded score ({path})" + WORDS.format(3, 2, 3, "value"), *files.feed) if part else bars)
    assert not wrong, "\n".join(["", *wrong])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        main(*(Path(name).resolve() for name in sys.argv[1:]), Path(directory))
    print("PASS test_twin_columns")
