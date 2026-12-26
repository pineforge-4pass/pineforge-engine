# SPDX-License-Identifier: Apache-2.0
"""Every reader of a price file refuses a quotation mark that is opened and never closed, or that only the mark
of a later cell closes, in the same words and with the place of the mark. A file that loses nothing by its marks
is read as before.

usage: test_open_quote.py batch <pineforge-run-test> <strategy library>
       test_open_quote.py live <pineforge-live> <strategy library>
"""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "docker"), str(ROOT / "scripts")]
import pf_bars
import run_json
import run_strategy
from test_batch_csv_read import KEY, load, packed

NEVER = ("a quotation mark is opened here and never closed, so the rest of the file can't be read; "
         "take it out or close it")
LATER = ("a quotation mark is opened here and closed only by the one on line {}, so the rows between them "
         "can't be read; take it out or close it")
NAMES = "timestamp,open,high,low,close,volume,note"
START, MINUTE = 1704067200000, 60_000


def bar(k):
    """Made prices of four digits, so that a cell begins in the same column of every row."""
    price = 1100 + k * 7919 % 997
    return price, price + 2, price - 1, price + 1, 10 + k % 90, START + k * MINUTE


def row(k, note=""):
    *prices, volume, stamp = bar(k)
    return ",".join(map(str, (stamp, *prices, volume, note)))


def opened(line, cell):
    """The line with a quotation mark in front of one of its cells."""
    cells = line.split(",")
    cells[cell] = '"' + cells[cell]
    return ",".join(cells)


def file(changed, count=8, end="\n"):
    """The names and so many bars, each on a line of its own with a cell for each name. Bar k stands on line k + 2."""
    more = "," * (changed.get(1, NAMES).count(",") - NAMES.count(","))
    lines = [NAMES, *(row(k) + more for k in range(count))]
    for number, line in changed.items():
        lines[number - 1] = line
    return "".join(line + end for line in lines)


THIN = opened(row(3, "thin trade"), 6)
# Where a mark is left open: the file, the line and the column of the mark, and the line of a later cell's mark if
# that one closes it.
BROKEN = {
    "in a column that nobody reads": (file({5: THIN}), 5, 38),
    "at a price": (file({5: opened(row(3), 4)}), 5, 30),
    "at the start of a row": (file({5: opened(row(3), 0)}), 5, 1),
    "at a name": (file({1: opened(NAMES, 6)}), 1, 38),
    "behind a byte order mark": ("\ufeff" + file({1: opened(NAMES, 6)}), 1, 38),
    "behind a closed cell of two lines": (
        file({1: NAMES + ",more", 5: row(3, '"a ""b"",\nc"') + ',"open'}), 6, 4),
    "behind letters of several bytes": (
        file({1: NAMES + ",more", 5: row(3, "\u00e9\u6f22") + ',"open'}), 5, 41),
    "where lines end with a carriage return": (file({5: THIN}, end="\r"), 5, 38),
    "where lines end with two characters": (file({5: THIN}, end="\r\n"), 5, 38),
    "in front of more characters than csv takes": (
        file({3002: opened(row(3000, "thin trade"), 6)}, 8000), 3002, 38),
    "in the last row, in front of a cell with a name": (file({9: opened(row(7), 4)}), 9, 30),
    "up to a cell in marks one line on": (file({5: THIN, 6: row(4, '"gap"')}), 5, 38, 6),
    "at a price, up to a cell in marks three lines on": (
        file({5: opened(row(3), 4), 8: row(6, '"gap"')}, end="\r\n"), 5, 30, 8),
    "up to a cell in marks behind more characters than csv takes": (
        file({3002: opened(row(3000, "thin trade"), 6), 7002: row(7000, '"gap"')}, 8000), 3002, 38, 7002),
}
# Files that lose nothing. All of them have the same eight bars.
WHOLE = {
    "closed marks, one mark doubled and a line feed between them": file({5: row(3, '"a ""b"",\nc"')}),
    "a closed cell of 100,000 characters": file({5: row(3, '"' + "word\n" * 20_000 + '"')}),
    "a closed cell of two lines, and spaces behind it": file({5: row(3, '"thin\ntrade"  ')}),
    "a closed cell of one line, and text behind it": file({5: row(3, '"thin" trade')}),
    "a mark inside a cell": file({5: row(3, '5" wide')}),
    "a mark in the last cell": file({9: opened(row(7, "thin"), 6)}),
    "a mark in the last cell, and no line end": file({9: opened(row(7, "thin"), 6)})[:-1],
    "a mark in the last cell, and a comma behind it": file({9: opened(row(7, "thin"), 6) + ", late"}),
    "a byte order mark in front of the names": "\ufeff" + file({}),
    "a byte order mark in front of names in marks": "\ufeff" + file({
        1: ",".join(f'"{name}"' for name in NAMES.split(","))}),
}
CLEAN = {key: value for key, value in os.environ.items() if not key.startswith(("PINEFORGE_", "PF_"))}


def refusal(output):
    """What a program says that refuses a file: one line of JSON and nothing else."""
    assert output.count(b"\n") == 1, output[-2000:]
    line = json.loads(output)
    return line["error"], line["code"], line["args"].get("reason")


def price_readers(runner, module, work, tf="1"):
    """Every reader of the price file `path`, by its name: what stands in front of the place in a refusal, its code and
    reason, and what gives the bars or the refusal. Those in `refusing` show their refusals alone. `tf` is the timeframe
    of the file, for the readers that are told one."""
    path, plain, coarse, out = (work / name for name in ("prices.csv", "plain.csv", "coarse.csv", "out.bin"))
    plain.write_text(file({}), encoding="utf-8")
    coarse.write_text("timestamp,open,high,low,close,volume\n" + "".join(
        f"{START + k * 5 * MINUTE},100,101,99,100,1\n" for k in range(2)), encoding="utf-8")

    def loaded(kind, *files, **parts):
        result, rows = load(runner, work, *files, **parts)
        if not result.returncode:
            return b"".join(one[:48] for one in rows[kind])
        assert result.returncode == 1, result
        return refusal(result.stdout)

    def program(*command):
        result = subprocess.run(command, capture_output=True, env=CLEAN)
        if not result.returncode:
            return b""
        assert result.returncode == 1, result
        return refusal(result.stdout)

    def converted(mode):
        result = subprocess.run([runner, "csv2bin", mode, "--symbol", KEY, "--tf", tf, path, out],
                                capture_output=True, env=CLEAN)
        if not result.returncode:
            return out.read_bytes()
        assert result.returncode == 2, result
        return refusal(result.stderr)

    def python(read):
        try:
            return bytes(read())
        except Exception as error:
            return str(error), getattr(error, "code", None), getattr(error, "code_args", {}).get("reason")

    def converted_by_python(feed):
        pf_bars.convert_csv(path, out, symbol=KEY, tf=tf, feed=feed)
        return out.read_bytes()

    def trimmed():
        kept = run_strategy._trim_ohlcv_csv(path, -(2**62), None)  # ahead of all rows
        try:
            return run_strategy._load_bars(kept)[0]
        finally:
            kept.unlink()

    def without_numpy():
        with patch.dict(sys.modules, {"numpy": None}):
            return run_strategy._load_bars(path)[0]

    older = SimpleNamespace(strategy_set_aux_security_feed=None)  # a library that reads no CSV
    chart = "chart_bars_unreadable", "value"
    feed = "symbol_feeds_refused", "feed_not_utf8_csv"
    readers = {
        "pineforge-run, chart": (f"--ohlcv: {path}", *chart, lambda: loaded("chart", path)),
        "pineforge-run, another symbol": (
            f"--symbol-feeds: {path}", *feed, lambda: loaded("feed", plain, path, timeframe=tf)),
        "pineforge-run csv2bin, chart": (f"--ohlcv: {path}", *chart, lambda: converted("--chart")),
        "pineforge-run csv2bin, feed": (f"--symbol-feeds: {path}", *feed, lambda: converted("--feed")),
        "run_json.py, chart": (f"--ohlcv: {path}", *chart, lambda: python(lambda: run_json.load_bars(path)[0])),
        "run_json.py, chart, by the library": (
            f"--ohlcv: {path}", *chart, lambda: python(lambda: run_json.load_bars(path, module)[0])),
        "run_json.py, request bars": (
            f"--aux-security-feed: {path}", "run_request_invalid", None,
            lambda: python(lambda: run_json._AuxSecurityFeed(older, path, tf).bars)),
        "run_json.py, another symbol": (
            f"--symbol-feeds: feed {KEY}@{tf} ({path})", *feed,
            lambda: python(lambda: run_json._load_symbol_feed(path, KEY, tf)["bars"])),
        "run_json.py csv2bin, chart": (
            f"csv2bin: {path}", *chart, lambda: python(lambda: converted_by_python(False))),
        "run_json.py csv2bin, feed": (
            f"csv2bin: {path}", *feed, lambda: python(lambda: converted_by_python(True))),
        "run_strategy.py": (
            f"OHLCV CSV {path}", None, None, lambda: python(lambda: run_strategy._load_bars(path)[0])),
        "run_strategy.py without NumPy": (f"OHLCV CSV {path}", None, None, lambda: python(without_numpy)),
        "run_strategy.py, the file for the image": (f"OHLCV CSV {path}", None, None, lambda: python(trimmed)),
    }
    refusing = {
        "pineforge-run, the exchange's own file": (
            f"--symbol-feeds: {path}", *feed, lambda: loaded("feed", plain, plain, own_feeds={tf: str(path)})),
        "run_json.py as a program": (
            f"--ohlcv: {path}", *chart,
            lambda: program(sys.executable, "-B", ROOT / "docker" / "run_json.py", "--so", module,
                            "--ohlcv", path, "--input-tf", tf, "--script-tf", tf)),
    }
    if tf == "1":  # the chart here has bars of five minutes
        refusing["pineforge-run, request bars"] = (
            f"--aux-security-feed: {path}", "security_feed_refused", "aux_feed_shape",
            lambda: program(runner, "--so", module, "--ohlcv", coarse, "--input-tf", "5", "--script-tf", "5",
                            "--spill-dir", work, "--aux-security-feed", path, "--aux-security-input-tf", "1"))
    return SimpleNamespace(path=path, plain=plain, loaded=loaded, feed=feed, readers=readers, refusing=refusing)


def differs(name, reader, read, expected):
    """What this reader answers, if it isn't what is expected."""
    got = read()
    if got == expected:
        return []
    got = f"{len(got) // 48} bars and not a word" if isinstance(got, bytes) else got
    return [f"{name}: {reader}: {got}"]


def batch(runner, module, work):
    files, wrong = price_readers(runner, module, work), []
    path, plain, feed = files.path, files.plain, files.feed
    for name, (text, line, column, *end) in BROKEN.items():
        path.write_bytes(text.encode())
        words = LATER.format(*end) if end else NEVER
        for reader, (front, code, reason, read) in {**files.readers, **files.refusing}.items():
            wrong += differs(f"open {name}", reader, read,
                             (f"{front} line {line}, column {column}: {words}", code, reason))
    for name, text in WHOLE.items():
        path.write_bytes(text.encode())
        for reader, (_, _, _, read) in files.readers.items():
            wrong += differs(name, reader, read, b"".join(packed(map(bar, range(8)))))
    path.write_text("chart_open_ms,value,note\n" + "".join(
        f"{START + k * MINUTE},{k}," + ('"thin\n' if k == 1 else "\n") for k in range(4)), encoding="utf-8")
    wrong += differs("open in a column that nobody reads", "pineforge-run, a recorded series",
                     lambda: files.loaded("feed", plain, plain, recorded=[{"key": "score", "file": str(path)}]),
                     (f"--symbol-feeds: recorded score ({path}) line 3, column 17: {NEVER}", *feed))
    assert not wrong, "\n".join(["", *wrong])


def live(runner, strategy, work):
    """The history of a live run takes no quotation marks at all."""
    path, feed, ledger = work / "history.csv", work / "feed.jsonl", work / "ledger.sqlite3"
    feed.write_text("", encoding="utf-8")
    names = NAMES.removesuffix(",note")
    lines = [names, *(row(k).removesuffix(",") for k in range(8))]
    place = "warmup line {}, column {}: " + NEVER
    for name, number, line, words in (
            ("open at a volume", 5, opened(lines[4], 5), place.format(5, 35)),
            ("open at a price", 5, opened(lines[4], 4), place.format(5, 30)),
            ("open at a name", 1, opened(names, 5), place.format(1, 31)),
            ("open in the last row", 9, opened(lines[8], 5), place.format(9, 35)),
            ("closed", 5, opened(lines[4], 5) + '"', "expected number")):
        path.write_text("".join((line if at == number else lines[at - 1]) + "\n" for at in range(1, 10)),
                        encoding="utf-8")
        result = subprocess.run([
            runner, "run", "--strategy", strategy, "--warmup", path, "--mode", "bars", "--ledger", ledger,
            "--webhook-url", "http://127.0.0.1:1/unused", "--allow-insecure-http", "--feed", feed,
            "--script-tf", "1", "--symbol", "TEST:MADE"], capture_output=True, text=True, env=CLEAN)
        assert result.returncode == 1 and not ledger.exists(), (name, result)
        assert result.stderr.splitlines()[-1] == f"pineforge-live: {words}", (name, result.stderr)


if __name__ == "__main__":
    case, program, library = sys.argv[1], *(Path(name).resolve() for name in sys.argv[2:])
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        {"batch": batch, "live": live}[case](program, library, Path(directory))
    print(f"PASS test_open_quote {case}")
