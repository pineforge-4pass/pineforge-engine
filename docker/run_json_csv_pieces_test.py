"""run_json.py reads a CSV of bars in pieces and keeps the rows, sums and refusals
of the frozen reader, which held the whole file.
"""
import ctypes
import hashlib
import os
import struct
import threading
from types import SimpleNamespace

import pytest

import run_json
from run_json_fused_test_support import frozen

HEADER = b"timestamp,open,high,low,close,volume\n"
CLOSES = b"timestamp,open,high,low,close,volume,time_close\n"
GOOD = b"1000,1,2,0.5,1.5,3\n"
NEXT = b"61000,1.5,2.5,1,2,4\n"
BOTH = HEADER + GOOD + NEXT
START = 1_700_000_000_000
MINUTE = 60_000
PIECE = 65536

# Each file of another symbol's bars, and the reason of its refusal.
FEEDS = {
    "plain": (BOTH, None),
    "mark-at-the-start": (b"\xef\xbb\xbf" + BOTH, None),
    "no-last-line-end": (BOTH[:-1], None),
    "crlf": (BOTH.replace(b"\n", b"\r\n"), None),
    "cr": (BOTH.replace(b"\n", b"\r"), None),
    "blank-lines": (HEADER + b"\n" + GOOD + b"\r\n\n" + NEXT + b"\n", None),
    "quoted": (b'note,volume,close,low,high,open,timestamp\n'
               b'"a ""b"",\r\nc","3",1.5,0.5,2,1,"1000"\n,4,2,1,2.5,1.5,61000\n', None),
    "volume-unknown": (HEADER + b"1000,1,2,0.5,1.5,\n61000,1.5,2.5,1,2,nan\n", None),
    "no-volume-column": (b"timestamp,open,high,low,close\n1000,1,2,0.5,1.5\n", None),
    "close-times": (CLOSES + b"1000,1,2,0.5,1.5,3,31000\n61000,1.5,2.5,1,2,4,\n", None),
    # expectation corrected: ",x,y" -> ", ,", because a text behind the last column is refused (tests/test_row_cells.py).
    "more-cells-than-columns": (HEADER + b"1000,1,2,0.5,1.5,3, ,\n", None),
    "the-volume-in-no-row": (HEADER + b"1000,1,2,0.5,1.5\n61000,1.5,2.5,1,2\n", None),
    "header-only": (HEADER, None),
    "empty": (b"", "feed_columns_missing"),
    "missing-columns": (b"timestamp,open,low,volume\n1000,1,0.5,3\n", "feed_columns_missing"),
    "not-a-number": (HEADER + b"\n" + GOOD + b"61000,x,2,0.5,1.5,3\n", "feed_value_not_number"),
    "negative-volume": (HEADER + b"1000,1,2,0.5,1.5,-3\n", "feed_value_invalid"),
    "infinite-price": (HEADER + b"1000,1,inf,0.5,1.5,3\n", "feed_value_invalid"),
    # expectation corrected: 2**53 -> -2**53, because a time behind 2099 has words that the frozen reader doesn't know.
    "time-out-of-range": (HEADER + b"-9007199254740992,1,2,0.5,1.5,3\n", "feed_time_out_of_range"),
    "close-out-of-range": (CLOSES + b"1000,1,2,0.5,1.5,3,9007199254740992\n",
                           "feed_time_out_of_range"),
    "same-time-twice": (HEADER + GOOD + GOOD, "feed_not_increasing"),
    "close-not-after-open": (CLOSES + b"1000,1,2,0.5,1.5,3,1000\n", "feed_close_time_invalid"),
    "close-behind-the-next-open": (HEADER + GOOD + b"1500,1,2,0.5,1.5,3\n",
                                   "feed_close_time_invalid"),
    # Every row is read before the order of the rows is judged, first fault first.
    "bad-price-behind-a-wrong-order": (HEADER + NEXT + GOOD + b"121000,x,2,0.5,1.5,3\n",
                                       "feed_value_not_number"),
    "bad-byte-behind-a-wrong-order": (HEADER + NEXT + GOOD + b"121000,1,2,0.5,\xff,3\n",
                                      "feed_not_utf8_csv"),
    "wrong-order-behind-a-wrong-close": (CLOSES + b"1000,1,2,0.5,1.5,3,1000\n"
                                         b"900,1,2,0.5,1.5,3,\n800,1,2,0.5,1.5,3,\n",
                                         "feed_not_increasing"),
    "bad-byte-behind-many-rows": (HEADER + b"".join(
        b"%d,1,2,0.5,1.5,3\n" % (START + i * MINUTE) for i in range(3000)) + b"\xff\n",
        "feed_not_utf8_csv"),
}


def _feed(runner, path):
    try:
        feed = runner._load_symbol_feed(path, "TEST:OTHER", "1")
    except Exception as error:
        return type(error).__name__, str(error), getattr(error, "code_args", None)
    return bytes(feed["bars"]), bytes(feed["close_ms"]), feed["n"], feed["timeframe"], feed["record"]


@pytest.mark.parametrize("name", FEEDS)
def test_another_symbols_odd_file(tmp_path, frozen, name):
    raw, reason = FEEDS[name]
    path = tmp_path / "feed.csv"
    path.write_bytes(raw)
    outcome = _feed(run_json, path)
    assert outcome == _feed(frozen, path)
    if reason is None:
        assert outcome[2] == len(outcome[1]) // 8, "NOT COMPARED: the file was refused"
    else:
        assert outcome[2] == {"reason": reason}


@pytest.mark.parametrize("name", ("absent", "directory"))
def test_another_symbols_unreadable_file(tmp_path, frozen, name):
    path = tmp_path / name if name == "absent" else tmp_path
    outcome = _feed(run_json, path)
    assert outcome == _feed(frozen, path)
    assert outcome[2] == {"reason": "feed_unreadable"}


@pytest.mark.parametrize("rows", (256, 257, 3000))
def test_another_symbols_rows_go_in_by_the_batch(tmp_path, frozen, monkeypatch, rows):
    """One step into the arrays for each row slowed down a run with many symbols."""
    path = tmp_path / "feed.csv"
    path.write_bytes(HEADER + b"".join(
        b"%d,%d.25,%d.5,0.%d,%d,%d\n" % (START + i * MINUTE, i, i + 1, i % 7, i % 11, i % 13)
        for i in range(rows)))
    expected, steps, add = _feed(frozen, path), [], run_json._Records.add

    def counted(self, data):
        steps.append(len(data))
        add(self, data)

    monkeypatch.setattr(run_json._Records, "add", counted)
    assert _feed(run_json, path) == expected and expected[2] == rows
    batches = rows // run_json._BAR_BULK_SLAB_ROWS + 1
    assert len(steps) <= 2 * batches, f"{len(steps)} steps for {rows} rows"


def _chart(runner, path):
    try:
        bars, count, digest = runner.load_bars(path)
    except runner.ChartBarsError as error:
        return str(error).replace(str(path), "PATH"), error.code_args
    return bytes(bars), count, digest


def _canonical(count, longer=0):
    """Rows for the packed path; the first ones are longer by so many digits in all."""
    lines = [HEADER]
    for i in range(count):
        zeros = min(longer, 20)
        longer -= zeros
        lines.append(b"%d,100.0,102.0,99.0,101.0,10.0%s\n" % (START + i * MINUTE, b"0" * zeros))
    return b"".join(lines)


def test_a_piece_may_end_on_any_byte_of_a_canonical_row(tmp_path, frozen, monkeypatch):
    path = tmp_path / "chart.csv"
    row = len(_canonical(2)) - len(_canonical(1))
    for longer in range(row + 1):
        path.write_bytes(_canonical(1600, longer))
        assert path.stat().st_size > PIECE, "NOT COMPARED: one piece holds the file"
        expected = _chart(frozen, path)
        with monkeypatch.context() as patch:
            patch.setattr(run_json.csv, "DictReader", None)  # the packed path needs none
            assert _chart(run_json, path) == expected, f"longer by {longer}"


@pytest.mark.parametrize("name", ("canonical", "quoted", "refused"))
def test_a_chart_from_a_pipe(tmp_path, name):
    """Same outcome as from the file, and the writer can finish even after a refusal."""
    raw = _canonical(4000)
    if name == "quoted":
        raw = raw.replace(b"100.0", b'"100.0"')
    if name == "refused":
        raw = raw.replace(b"100.0", b"x", 1)
    path, pipe = tmp_path / "chart.csv", tmp_path / "pipe.csv"
    path.write_bytes(raw)
    os.mkfifo(pipe)
    written = []
    writer = threading.Thread(target=lambda: written.append(pipe.write_bytes(raw)), daemon=True)
    writer.start()
    outcome = _chart(run_json, pipe)
    writer.join()
    assert written == [len(raw)]
    assert outcome == _chart(run_json, path)
    assert (outcome[1] == 4000) == (name != "refused")


@pytest.mark.parametrize("name", ("canonical", "quoted", "pipe"))
def test_request_bars_carry_both_sums_of_the_whole_file(tmp_path, name):
    raw = _canonical(4000)
    if name == "quoted":
        raw = b"\xef\xbb\xbf" + raw.replace(b"100.0", b'"100.0"').replace(b"\n", b"\r\n")
    path = tmp_path / "bars.csv"
    if name == "pipe":
        os.mkfifo(path)
        threading.Thread(target=path.write_bytes, args=(raw,), daemon=True).start()
    else:
        path.write_bytes(raw)
    feed = run_json._AuxSecurityFeed(
        SimpleNamespace(strategy_set_aux_security_feed=None), path, "1")
    values = b"".join(struct.pack("<5dq", 100, 102, 99, 101, 10, START + i * MINUTE)
                      for i in range(4000))
    assert feed.count == 4000 and bytes(feed.bars) == values
    assert ctypes.sizeof(feed.bars) == len(values)
    assert feed.record == {
        "input_tf": "1",
        "source_file_sha256": hashlib.sha256(raw).hexdigest(),
        "source_values_sha256": hashlib.sha256(
            b"pineforge:ohlcv:barc-le:v1\0" + values).hexdigest()}
