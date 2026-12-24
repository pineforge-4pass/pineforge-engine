#!/usr/bin/env python3
"""The reader of a run's result file gives every value back, and refuses whatever isn't right.

The small files with their values lie in tests/fixtures/result_file. Files with a fault are put together here with a
right check sum, so that the reader has to find the fault itself and to name its byte.
"""
from __future__ import annotations

import csv
import hashlib
import io
from itertools import accumulate
import json
import math
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import threading
import unittest

ROOT = Path(__file__).resolve().parent.parent
READER = ROOT / "docker" / "pineforge_result_file.py"
FILES = ROOT / "tests" / "fixtures" / "result_file"
sys.path.insert(0, str(READER.parent))

from pineforge_result_file import ResultCheck, ResultFile, ResultFormatError, StudyFile, blocks

NAMES = ("nothing", "small", "blocks", "whole", "edges", "later")
SHORT = ("nothing", "small", "later")
MISSING = struct.pack("<Q", 0x7FF8000000000000)


def stored(name):
    return (FILES / f"{name}.pfr").read_bytes()


def kept(name):
    return json.loads((FILES / f"{name}.json").read_text(encoding="utf-8"))


def exact(values):
    """The values as the files beside the small ones have them: doubles as hexadecimal texts."""
    return [value.hex() if isinstance(value, float) else value for value in values]


def through_pipe(data):
    """The end of a pipe at which `data` comes out."""
    leave, enter = os.pipe()

    def fill():
        with open(enter, "wb") as sink:
            sink.write(data)

    threading.Thread(target=fill, daemon=True).start()
    return open(leave, "rb", buffering=0)


def fault_of(data):
    """Why a file is refused, or None when it is read to its last value. Any other error goes through."""
    try:
        result = ResultFile(stream=io.BytesIO(data))
    except ResultFormatError as fault:
        return fault
    for table in result.tables:
        for _ in result.rows(table):
            pass
    return None


# ---- a file from its parts ----


def u32(*numbers):
    return struct.pack(f"<{len(numbers)}I", *numbers)


def i32(*numbers):
    return struct.pack(f"<{len(numbers)}i", *numbers)


def u64(*numbers):
    return struct.pack(f"<{len(numbers)}Q", *numbers)


def i64(*numbers):
    return struct.pack(f"<{len(numbers)}q", *numbers)


def f64(*numbers):
    return struct.pack(f"<{len(numbers)}d", *numbers)


def packed(*numbers):
    """Up to 128 whole numbers, each with the bits that the largest needs."""
    width = max(numbers).bit_length()
    whole = sum(number << width * place for place, number in enumerate(numbers))
    return bytes([width]) + whole.to_bytes((len(numbers) * width + 7) // 8, "little")


def block(kind, columns=(), rows=1, content=b"", version=1, flags=0):
    head = 48 + 4 * len(columns)
    content = b"".join(columns) + content
    return (struct.pack("<8sHHIQQ8sII", b"PFRESULT", version, flags, head, head + len(content), rows,
                        kind.encode(), len(columns), 0) + u32(*map(len, columns)) + content)


def head(tables, **others):
    """The first block. `others` takes the place of a key or stands behind the six."""
    keys = {"schema": "pineforge-result", "version": 1, "run_id": "", "engine": "0.0.0", "tables": tables, "origin": {}}
    return block("head", content=json.dumps({**keys, **others}).encode())


def ended(data, counts, more=0, since=0):
    """`data` with an end behind it. `since` is the place of the check sum before, if there is one."""
    data += block("end", content=u32(more, len(counts)) + b"".join(
        struct.pack("<8sQ", table.encode(), rows) for table, rows in counts.items()) + bytes(32))[:-32]
    return data + hashlib.sha256(data[since:]).digest()


def one_block(types, columns, rows):
    """A whole file with one block of rows, and the place of each of its columns in the file."""
    start = head({"trace": [[f"c{place}", kind, ""] for place, kind in enumerate(types)]})
    places = list(accumulate(map(len, columns), initial=len(start) + 48 + 4 * len(columns)))
    return ended(start + block("trace", columns, rows), {"trace": rows}), places


def trials(numbers, states, parameters, objective, constraints=(), study=bytes(32), version=2, flags=0, feeds=b""):
    """A block of the optimizer's study file. A parameter is its kind, its encoding and its values."""
    forms = b"".join(bytes([kind, encoding, 0, 0]) for kind, encoding, _ in parameters)
    size = 80 + len(forms) + len(feeds)
    columns = u64(*numbers) + bytes(states)
    columns += b"".join(i32(*values) if encoding == 1 else f64(*values) for _, encoding, values in parameters)
    columns += b"".join(f64(*values) for values in (objective, *constraints))
    return (struct.pack("<8sHHIQQ4I32s", b"PFHWARM", version, flags, size, size + len(columns), len(numbers),
                        len(parameters), 1, len(constraints), 0, study) + forms + feeds + columns)


class SmallFiles(unittest.TestCase):
    def assert_rows(self, right, rows):
        """The same values of the same types: 0.0 isn't -0.0, and True isn't 1."""
        rows = [exact(row) for row in rows]
        self.assertEqual(len(right), len(rows))
        for place, (want, row) in enumerate(zip(right, rows)):
            self.assertEqual(json.dumps(want), json.dumps(row), f"row {place}")

    def assert_file(self, right, result):
        self.assertIsNone(result.fault)
        self.assertEqual((result.engine, result.run_id, result.origin), ("2.0.0", right["run_id"], right["origin"]))
        self.assertEqual(result.kinds_not_known, right["unknown"])
        self.assertEqual(result.report_text, right["report"])
        self.assertEqual(result.report, right["report"] and json.loads(right["report"]))
        self.assertEqual(list(result.tables), list(right["tables"]))
        self.assertEqual(result.counts, {table: len(rows) for table, rows in right["tables"].items()})
        for table, want in right["tables"].items():
            names = [column.name for column in result.tables[table]]
            rows = list(result.rows(table))
            self.assertTrue(all(list(row) == names for row in rows))
            self.assert_rows(want, map(dict.values, rows))
            if names:  # without a column there are rows, but no lists
                self.assert_rows(want, [row for part in result.columns(table) for row in zip(*part.values())])

    def test_every_value_comes_back(self):
        for name in NAMES:
            with self.subTest(name), ResultFile(FILES / f"{name}.pfr") as result:
                self.assert_file(kept(name), result)
                first = next(block for block in blocks(FILES / f"{name}.pfr") if block.kind == "end")
                self.assertEqual(result.sha256, first.data[-32:].hex())

    def test_the_columns_of_the_head(self):
        with ResultFile(FILES / "whole.pfr") as result:
            self.assertEqual(result.tables["equity"], (
                ("time_ms", "i64", "unix_ms"), ("equity", "f64?", "account_ccy"), ("open_profit", "f64?", "account_ccy")))
            self.assertEqual([column.name for column in result.tables["series"]],
                             ["row", "open_ms", "close_ms", "v0", "v1", "v2", "v3"])
            self.assertEqual(result.head["tables"]["constant"], [["c", "f64?", "", 3]])
        with ResultFile(FILES / "later.pfr") as result:
            self.assertEqual(result.head["made_by"], ["later", 2])

    def test_the_trials_of_a_study(self):
        """The optimizer keeps them in a file of this kind. Which columns the table has is up to the study."""
        columns = [["trial", "i64", ""], ["length", "f64?", ""], ["source", "u64", ""], ["pruned", "bool", ""],
                   ["error", "str?", ""]]
        data = ended(head({"trials": columns}) + block("trials", [
            b"\2" + i64(7, 1) + packed(0, 0),
            b"\4\1" + u32(1) + packed(0, 1, 0) + b"\1" + i64(5) + packed(0, 20) + b"\0" + u32(0),
            b"\0" + u64(3, 0, (1 << 64) - 1),
            b"\1" + u64(0) + packed(0, 0, 1),
            b"\6" + u32(1) + b"\0" + u64(6) + b"failed" + packed(0, 0, 1)], 3), {"trials": 3})
        self.assertIsNone(fault_of(data))
        with ResultFile(stream=io.BytesIO(data)) as result:
            self.assertEqual((result.counts, result.kinds_not_known, result.report), ({"trials": 3}, [], None))
            self.assertEqual(json.dumps(list(result.rows("trials"))), json.dumps([
                {"trial": 7, "length": 0.5, "source": 3, "pruned": False, "error": None},
                {"trial": 8, "length": None, "source": 0, "pruned": False, "error": None},
                {"trial": 9, "length": 2.5, "source": (1 << 64) - 1, "pruned": True, "error": "failed"}]))

    def test_a_pipe_gives_the_same(self):
        right, data = kept("whole"), stored("whole")
        with through_pipe(data) as stream, ResultFile(stream=stream) as result:
            self.assert_file(right, result)
        with tempfile.TemporaryDirectory() as folder:
            named = Path(folder) / "pipe"
            os.mkfifo(named)
            threading.Thread(target=named.write_bytes, args=(data,), daemon=True).start()
            with ResultFile(named) as result:
                self.assert_file(right, result)

    def test_block_by_block(self):
        right, data = kept("whole"), stored("whole")
        rows, check = {}, ResultCheck()
        with through_pipe(data) as stream:
            for part, made in check.read(stream):
                if made is not None:
                    values = [made.values(number) for number in range(len(made.types))]
                    rows.setdefault(part.kind, []).extend(zip(*values))
        self.assertTrue(check.ended)
        self.assertEqual(check.counts, {table: len(want) for table, want in right["tables"].items()})
        for table, want in right["tables"].items():
            self.assert_rows(want, rows[table])

    def test_the_blocks_of_a_file(self):
        data = stored("whole")
        right = [("head", 1), ("series", 130), ("trades", 25), ("events", 4), ("trace", 200), ("series", 170),
                 ("equity", 300), ("trades", 15), ("constant", 1), ("hashes", 300), ("end", 1), ("report", 1), ("end", 1)]
        for way in (dict(path=FILES / "whole.pfr"), dict(stream=io.BytesIO(data))):
            with self.subTest(way=list(way)):
                parts = [(part.kind, part.rows, part.data) for part in blocks(**way)]
                self.assertEqual([part[:2] for part in parts], right)
                self.assertEqual(b"".join(part[2] for part in parts), data)
        with self.assertRaises(ResultFormatError) as caught:
            list(blocks(stream=io.BytesIO(data), most=100))
        self.assertEqual((caught.exception.at, caught.exception.reason), (16, "size"))

    def test_long_blocks_come_in_pieces(self):
        """Whoever holds little at once still gets a long report and a long block of a later kind, but no long rows."""
        def rows(count):
            return block("trace", [b"\0" + i64(*range(count))], count)

        most, counts, text = 300, {"trace": 20}, json.dumps({"a": "b" * 800})
        start, later = head({"trace": [["c", "i64", ""]]}), block("later", content=bytes(range(250)) * 4)
        report = block("report", content=text.encode())
        first = ended(start + later + rows(20), counts, more=1)
        whole = ended(first + report, counts, since=len(first) - 32)

        check, parts = ResultCheck(), []
        with through_pipe(whole) as stream:
            for part, made in check.read(stream, most):
                self.assertEqual(part.at, sum(map(len, (data for _, data in parts))))
                self.assertEqual((part.head > 0, part.rows > 0), (whole[part.at:part.at + 8] == b"PFRESULT",) * 2)
                self.assertEqual(made is not None, part.kind == "trace")
                parts.append((part.kind, part.data))
        self.assertEqual(b"".join(data for _, data in parts), whole)
        self.assertEqual([(kind, len(data)) for kind, data in parts], [
            ("head", len(start)), *[("later", 300)] * 3, ("later", 148), ("trace", len(rows(20))), ("end", 104),
            *[("report", 300)] * 2, ("report", len(report) - 600), ("end", 104)])
        self.assertEqual((check.ended, check.counts, check.sha256), (True, counts, first[-32:].hex()))
        self.assertEqual((check.report, check.report_text), (None, ""))
        with ResultFile(stream=io.BytesIO(whole)) as result:
            self.assertEqual((result.report_text, result.kinds_not_known), (text, ["later"]))

        at, changed = len(first) + len(report), bytearray(whole)
        changed[at - 20] ^= 1
        for what, data, place, reason in (
            ("long rows", ended(start + rows(40), {"trace": 40}), len(start) + 16, "size"),
            ("a long head", head({"trace": [["c" * 300, "i64", ""]]}), 16, "size"),
            ("a second report", ended(first + report + report, counts, since=len(first) - 32), at + 32, "report"),
            ("a report that comes too early", ended(start + report, {"trace": 0}), len(start) + 32, "report"),
            ("another byte in the report", bytes(changed), len(whole) - 32, "sum"),
            ("a cut in the second piece of a later kind", whole[:len(start) + 301], len(start) + 301, "cut"),
            ("a cut behind a piece of the report", whole[:len(first) + 600], len(first) + 600, "cut"),
        ):
            with self.subTest(what):
                with self.assertRaises(ResultFormatError) as caught:
                    for _ in ResultCheck().read(io.BytesIO(data), most):
                        pass
                self.assertEqual((caught.exception.at, caught.exception.reason), (place, reason))

    def test_a_file_cut_at_every_byte(self):
        for name in SHORT:
            data = stored(name)
            for size in range(len(data)):
                fault = fault_of(data[:size])
                self.assertIsNotNone(fault, f"{name} cut at byte {size}")
                self.assertEqual((fault.at, fault.reason), (size, "cut"), f"{name} cut at byte {size}: {fault}")

    def test_what_a_cut_file_still_gives(self):
        right, data = kept("blocks")["tables"], stored("blocks")
        counts = {}
        for part in blocks(FILES / "blocks.pfr"):
            size = part.at + part.length // 2
            with self.subTest(kind=part.kind, size=size):
                with ResultFile(stream=io.BytesIO(data[:size]), check=False) as result:
                    self.assertEqual((result.fault.at, result.fault.reason), (size, "cut"))
                    self.assertEqual(result.counts, counts)
                    for table, rows in counts.items():
                        self.assert_rows(right[table][:rows], map(dict.values, result.rows(table)))
            if part.kind == "head":
                counts = dict.fromkeys(right, 0)
            elif part.kind in counts:
                counts[part.kind] += part.rows
        self.assertEqual(counts, {"equity": 5000, "trades": 1200})

    def test_every_byte_changed(self):
        for name in SHORT:
            data = stored(name)
            for place in range(len(data)):
                for change in (1, 255):
                    changed = bytearray(data)
                    changed[place] ^= change
                    self.assertIsNotNone(fault_of(bytes(changed)), f"{name} with another byte {place}")

    def test_every_byte_changed_behind_a_right_check_sum(self):
        """The file is read or refused with the one class of error, also with huge numbers wherever a length stands."""
        for name in ("small", "edges"):
            data = stored(name)[:-32]
            for place in range(len(data)):
                if place % 5000 and data[place:place + 16] == b"x" * 16:
                    continue  # one letter of the long text is like the other
                for change in (bytes([data[place] ^ 1]), b"\xff" * 4, b"\xff" * 8, b"\xff" * 7 + b"\x7f"):
                    changed = (data[:place] + change + data[place + len(change):])[:len(data)]
                    try:
                        fault_of(changed + hashlib.sha256(changed).digest())
                    except Exception as error:
                        self.fail(f"{name} with {change.hex()} at byte {place}: {error!r}")


class Faults(unittest.TestCase):
    def assert_refused(self, data, at, reason):
        fault = fault_of(data)
        self.assertIsNotNone(fault, "the file was read")
        self.assertEqual((fault.at, fault.reason), (at, reason), str(fault))

    def test_blocks(self):
        start = head({"trace": [["c", "i64", ""]]})
        good = block("trace", [b"\0" + i64(7)])
        at = len(start)
        self.assertIsNone(fault_of(ended(start + good, {"trace": 1})))

        def other(place, form, value):
            data = bytearray(good)
            struct.pack_into(form, data, place, value)
            return start + bytes(data)

        whole = ended(start + good, {"trace": 1})
        for what, data, place, reason in (
            ("no rows", start + block("trace", [b""], rows=0), at + 24, "frame"),
            ("too many rows", start + block("trace", [b"\2" + bytes(16 + 513)], rows=65537), at + 24, "frame"),
            ("a later version", start + block("trace", [b"\0" + i64(7)], version=2), at + 8, "version"),
            ("flags", start + block("trace", [b"\0" + i64(7)], flags=1), at + 8, "version"),
            ("a capital letter", start + block("Trace"), at + 32, "frame"),
            ("a kind without a name", start + block(""), at + 32, "frame"),
            ("a zero in the name", start + block("tra\0ce"), at + 32, "frame"),
            ("another file", other(0, "<Q", 1), at, "frame"),
            ("a block of a study file", start + b"PFHSTATE" + u64(24) + bytes(24), at, "frame"),
            ("a head of 44 bytes", other(12, "<I", 44), at + 12, "frame"),
            ("a head longer than the block", other(12, "<I", 1 << 31), at + 12, "frame"),
            ("a block shorter than its head", other(16, "<Q", 51), at + 12, "frame"),
            ("a head for more columns", other(12, "<I", 56), at + 40, "frame"),
            ("something behind the columns", other(44, "<I", 1), at + 40, "frame"),
            ("columns that are too long", other(48, "<I", 10), at + 48, "frame"),
            ("a second head", start + start, at + 32, "head"),
            ("rows in front of the head", good + start, 32, "head"),
            ("a later kind in front of the head", block("later") + start, 32, "head"),
            ("a table that the head doesn't name", start + block("trades", [b"\0" + i64(7)]), at + 32, "table"),
            ("a column too many", start + block("trace", [b"\0" + i64(7)] * 2), at + 40, "table"),
            ("an end with a column", start + block("end", [b""]), at + 24, "frame"),
            ("a report of two rows", start + block("report", rows=2, content=b"{}"), at + 24, "frame"),
        ):
            with self.subTest(what):
                self.assert_refused(ended(data, {"trace": 1}), place, reason)
        for length in (1 << 32, 1 << 63, (1 << 64) - 1):
            with self.subTest("a huge block", length=length):
                data = ended(other(16, "<Q", length), {"trace": 1})
                self.assert_refused(data, len(data), "cut")
        with self.subTest("a byte behind the end"):
            self.assert_refused(whole + b"\0", len(whole), "behind")

    def test_heads(self):
        def text(*pairs):
            return "{" + ",".join(f"{json.dumps(key)}:{json.dumps(value)}" for key, value in pairs) + "}"

        six = (("schema", "pineforge-result"), ("version", 1), ("run_id", ""), ("engine", ""), ("tables", {}), ("origin", {}))

        def with_table(*columns):
            return text(*six[:4], ("tables", {"trace": list(columns)}), six[5])

        for what, content in (
            ("blanks", json.dumps(dict(six), indent=2)),
            ("a later key", text(*six, ("later", [1]), ("later", {"tables": 1}))),
            ("64 tables", text(*six[:4], ("tables", {f"t{'abcdefgh'[n % 8]}{'abcdefgh'[n // 8]}": n for n in range(64)}), six[5])),
            ("no column of a kind", with_table(["v", "f64?", "", 0])),
            ("65,536 columns", with_table(["v", "f64?", "", 65535], ["w", "f64?", ""])),
            ("escapes in the names", with_table(["v", "f64?", ""]).replace("schema", r"\u0073chema").replace("trace", r"tr\u0061ce")),
            ("blanks behind an origin", text(*six[:5], ("origin", {"feed": {}})).replace("}}}", "} }\n } ")),
        ):
            with self.subTest(what):
                tables = json.loads(content)["tables"]
                self.assertIsNone(fault_of(ended(block("head", content=content.encode()), dict.fromkeys(tables, 0))))

        for what, content in (
            ("nothing", ""),
            ("a list", "[]"),
            ("no key", "{}"),
            ("a key less", text(*six[:5])),
            ("another order", text(six[1], six[0], *six[2:])),
            ("a key in front", text(("later", 1), *six)),
            ("a key twice", text(*six, six[0])),
            ("another schema", text(("schema", "pf-report-sink"), *six[1:])),
            ("version 2", text(six[0], ("version", 2), *six[2:])),
            ("version 1.0", text(six[0], ("version", 1.0), *six[2:])),
            ("version true", text(six[0], ("version", True), *six[2:])),
            ("a run_id that is a number", text(*six[:2], ("run_id", 1), *six[3:])),
            ("no engine", text(*six[:3], ("engine", None), *six[4:])),
            ("tables as a list", text(*six[:4], ("tables", []), six[5])),
            ("origin as a text", text(*six[:5], ("origin", ""))),
            ("NaN", text(*six[:5], ("origin", {"x": math.nan}))),
            ("65 tables", text(*six[:4], ("tables", {f"t{'abcdefghi'[n % 9]}{'abcdefgh'[n // 9]}": [] for n in range(65)}), six[5])),
            ("a table twice", text(*six[:4], ("tables", {}), six[5]).replace('"tables":{}', '"tables":{"trace":[],"trace":[]}')),
            ("a table with a digit", text(*six[:4], ("tables", {"trace2": []}), six[5])),
            ("a table named end", text(*six[:4], ("tables", {"end": []}), six[5])),
            ("columns as an object", text(*six[:4], ("tables", {"trace": {}}), six[5])),
            ("a column without a unit", with_table(["v", "f64?"])),
            ("a column with five members", with_table(["v", "f64?", "", 1, 1])),
            ("a column without a name", with_table([1, "f64?", ""])),
            ("an unknown type", with_table(["v", "f32", ""])),
            ("a negative number of columns", with_table(["v", "f64?", "", -1])),
            ("half a column", with_table(["v", "f64?", "", 0.5])),
            ("true columns", with_table(["v", "f64?", "", True])),
            ("a huge number of columns", with_table(["v", "f64?", "", 10 ** 18])),
            ("more than 65,536 columns", with_table(["v", "f64?", "", 65536], ["w", "f64?", ""])),
        ):
            with self.subTest(what):
                self.assert_refused(ended(block("head", content=content.encode()), {}), 48, "head")
        with self.subTest("no JSON behind its beginning"):
            self.assert_refused(ended(block("head", content='{"ü" 1}'.encode()), {}), 48 + 6, "head")
        with self.subTest("no UTF-8"):
            self.assert_refused(ended(block("head", content=b'{"a\xff":1}'), {}), 48 + 3, "head")
        with self.subTest("a hundred thousand lists in each other"):
            self.assert_refused(ended(block("head", content=b"[" * 100000 + b"]" * 100000), {}), 48, "head")

    def test_reports_and_ends(self):
        start = head({"trace": [["c", "i64", ""]]})
        rows = start + block("trace", [b"\0" + i64(7)])
        counts = {"trace": 1}
        first = ended(rows, counts, more=1)
        report = block("report", content=b'{"a":1}\n')
        whole = ended(first + report, counts, since=len(first) - 32)
        with ResultFile(stream=io.BytesIO(whole)) as result:
            self.assertEqual((result.report, result.report_text), ({"a": 1}, '{"a":1}\n'))
            self.assertEqual(result.sha256, first[-32:].hex())

        def behind(content):
            return ended(first + block("report", content=content), counts, since=len(first) - 32)

        at, end = len(first), len(rows)
        right = ended(rows, counts)
        for what, data, place, reason in (
            ("a report in front of the first end", ended(rows + report, counts), end + 32, "report"),
            ("two reports", ended(first + report + report, counts, since=at - 32), at + len(report) + 32, "report"),
            ("no JSON", behind(b'{"a":}'), at + 48 + 5, "report"),
            ("Infinity", behind(b'{"a":-Infinity}'), at + 48, "report"),
            ("no UTF-8", behind(b'{"a\xc3"}'), at + 48 + 3, "report"),
            ("an end that says 2", ended(rows, counts, more=2), end + 48, "end"),
            ("a row less", ended(rows, {"trace": 0}), end + 64, "end"),
            ("another table", ended(rows, {"trades": 1}), end + 56, "end"),
            ("a table less", ended(rows, {}), end + 16, "end"),
            ("a table more", ended(rows, {"trace": 1, "trades": 0}), end + 16, "end"),
            ("a wrong check sum", right[:-1] + bytes([right[-1] ^ 1]), len(right) - 32, "sum"),
            ("a check sum without the one before", ended(first + report, counts, since=at), len(whole) - 32, "sum"),
            ("a check sum over the whole file", ended(first + report, counts), len(whole) - 32, "sum"),
            ("a last end that says 1", first, at, "cut"),
            ("a report behind the last end", right + report, len(right), "behind"),
        ):
            with self.subTest(what):
                self.assert_refused(data, place, reason)

    def test_columns(self):
        def decimal(power=0, missing=u32(0), whole=b"\1" + i64(0) + b"\0", beside=b"\0", odd=u32(0)):
            return b"\4" + bytes([power]) + missing + whole + beside + odd

        def total(other=1, runs=1, starts=b"\0" + u64(0), bases=b"\0" + f64(1.0), beside=b"\0"):
            return b"\5" + u32(other, runs) + starts + bases + beside

        def texts(many=1, sizes=b"\0" + u64(1), letters=b"a", places=packed(1, 1)):
            return b"\6" + u32(many) + sizes + letters + places

        plain = b"\0" + f64(1.0, 2.0)
        infinite = 0x7FF0000000000000
        pair = ["f64?", "f64?"]
        for types, columns, rows in ((["f64?"], [decimal()], 2), (pair, [total(), plain], 2), (["str"], [texts()], 2)):
            with self.subTest("right", types=types):
                self.assertIsNone(fault_of(one_block(types, columns, rows)[0]))

        # What is wrong, the types, the columns, the rows, and the byte of the first column that has to be named.
        for what, types, columns, rows, place in (
            ("no byte", ["i64"], [b""], 1, 0),
            ("an unknown encoding", ["i64"], [b"\7" + bytes(8)], 1, 0),
            ("whole numbers as decimals", ["u64"], [decimal()], 1, 0),
            ("too short", ["u64"], [b"\0" + bytes(15)], 2, 1),
            ("a byte left over", ["hex64"], [b"\0" + bytes(9)], 1, 9),
            ("65 bits", ["i64"], [b"\1" + bytes(8) + b"\x41" + bytes(9)], 1, 9),
            ("a bit behind the last number", ["i64"], [b"\1" + bytes(8) + b"\1\2"], 1, 10),
            ("a step without a second value", ["i64"], [b"\3" + i64(5, 1)], 1, 9),
            ("neither true nor false", ["bool"], [b"\0" + u64(2)], 1, 0),
            ("doubles as steps", ["f64?"], [b"\2" + bytes(16)], 1, 0),
            ("doubles as texts", ["f64?"], [texts()], 2, 0),
            ("an infinite value", ["f64?"], [b"\0" + f64(1.0, math.inf)], 2, 9),
            ("another mark for a missing value", ["f64?"], [b"\0" + u64(0x7FF8000000000001)], 1, 1),
            ("a missing value where none can be", ["f64"], [b"\0" + MISSING], 1, 0),
            ("a missing decimal where none can be", ["f64"], [decimal(missing=u32(1) + packed(1, 0))], 2, 0),
            ("10^23", ["f64?"], [decimal(power=23)], 1, 1),
            ("more missing rows than marks", ["f64?"], [decimal(missing=u32(2) + packed(1, 0))], 2, 2),
            ("more missing rows than rows", ["f64?"], [decimal(missing=u32((1 << 32) - 1) + packed(1, 1))], 2, 2),
            ("a mark that is 2", ["f64?"], [decimal(missing=u32(2) + packed(2, 0))], 2, 2),
            ("plain whole numbers in a decimal", ["f64?"], [decimal(whole=b"\0" + i64(1))], 1, 6),
            ("2^53", ["f64?"], [decimal(whole=b"\1" + i64(1 << 53) + b"\0")], 1, 6),
            ("-2^53", ["f64?"], [decimal(whole=b"\1" + i64(-1 << 53) + b"\0")], 1, 6),
            ("a decimal that isn't finite", ["f64?"], [decimal(beside=packed(2 * infinite))], 1, 6),
            ("an odd value behind the last row", ["f64?"], [decimal(odd=u32(1, 1) + f64(1.0))], 1, 21),
            ("an odd value twice", ["f64?"], [decimal(odd=u32(2, 1) + f64(1.0) + u32(1) + f64(2.0))], 2, 33),
            ("an odd value that isn't finite", ["f64?"], [decimal(odd=u32(1, 0) + f64(math.nan))], 1, 6),
            ("a sum with itself", pair, [total(other=0), plain], 2, 1),
            ("a sum with no column", pair, [total(other=2), plain], 2, 1),
            ("a sum with whole numbers", ["f64?", "i64"], [total(), b"\0" + i64(1, 2)], 2, 1),
            ("a sum with a sum", pair, [total(), total(other=0)], 2, 1),
            ("no run", pair, [total(runs=0), plain], 2, 5),
            ("more runs than rows", pair, [total(runs=3), plain], 2, 5),
            ("a first run behind the first row", pair, [total(starts=b"\0" + u64(1)), plain], 2, 9),
            ("a run twice", pair, [total(runs=2, starts=b"\0" + u64(0, 0)), plain], 2, 9),
            ("a run behind the last row", pair, [total(runs=2, starts=b"\0" + u64(0, 2)), plain], 2, 9),
            ("a run without a base", pair, [total(bases=b"\0" + MISSING), plain], 2, 18),
            ("a base that is a sum", pair, [total(bases=total()), plain], 2, 18),
            ("a sum that isn't finite", pair, [total(bases=b"\0" + f64(0.0), beside=packed(1 << 63, 0)), plain], 2, 27),
            ("texts as numbers", ["str?"], [b"\0" + bytes(16)], 2, 0),
            ("more texts than rows", ["str?"], [texts(many=3)], 2, 1),
            ("a text that is too long", ["str?"], [texts(sizes=b"\0" + u64((1 << 64) - 1))], 2, 14),
            ("a text that isn't UTF-8", ["str?"], [texts(sizes=b"\0" + u64(2), letters=b"a\xff")], 2, 15),
            ("a row with a text that isn't there", ["str?"], [texts(places=packed(2, 1))], 2, 15),
            ("a missing text where none can be", ["str"], [texts(places=packed(0, 1))], 2, 0),
        ):
            with self.subTest(what):
                data, places = one_block(types, columns, rows)
                self.assert_refused(data, places[0] + place, "column")

    def test_numbers_begin_again_behind_the_highest(self):
        top = (1 << 64) - 1
        for kind, column, right in (
            ("u64", b"\1" + u64(top) + packed(0, 1, 2), [top, 0, 1]),
            ("i64", b"\1" + i64((1 << 63) - 1) + packed(0, 1, 2), [(1 << 63) - 1, -1 << 63, 1 - (1 << 63)]),
            ("i64?", b"\1" + i64((1 << 63) - 1) + packed(0, 1, 2), [(1 << 63) - 1, None, 1 - (1 << 63)]),
            ("u64", b"\2" + u64(1, top) + packed(0, 0), [1, 0, top]),
            ("i64", b"\3" + i64(0, (1 << 63) - 1) + packed(2), [0, (1 << 63) - 1, -1]),
            # -1.0 three times: one place on, more places on than 63 bits can count, and as it is.
            ("f64?", b"\4\0" + u32(0) + b"\1" + i64(-1) + b"\0" + packed(1, 0x8000000000000001, 0) + u32(0),
             [-0.9999999999999999, sys.float_info.max, -1.0]),
        ):
            with self.subTest(kind=kind, column=column.hex()):
                data, _ = one_block([kind], [column], 3)
                self.assertIsNone(fault_of(data))
                with ResultFile(stream=io.BytesIO(data)) as result:
                    self.assertEqual(next(result.columns("trace")), {"c0": right})


class StudyFiles(unittest.TestCase):
    def test_every_value_comes_back(self):
        right = kept("study")
        study = StudyFile(FILES / "study.warm")
        self.assertEqual(json.dumps({name: exact(values) for name, values in study.columns.items()}),
                         json.dumps(right["columns"]))
        self.assertEqual(study.state_blocks, right["state_blocks"])
        self.assertEqual([part.rows for part in blocks(FILES / "study.warm") if part.name == "PFHWARM"], right["blocks"])

    def test_names_of_the_parameters(self):
        right = kept("study")["columns"]
        study = StudyFile(FILES / "study.warm", ["width", "length"])
        self.assertEqual(list(study.columns), ["trial_id", "state", "length", "width", "objective", "constraint_1"])
        self.assertEqual(study.columns["length"], right["parameter_1"])
        for names in (["length"], ["state", "width"]):
            with self.subTest(names=names), self.assertRaises(ValueError):
                StudyFile(FILES / "study.warm", names)

    def test_each_kind_of_parameter(self):
        parameters = [(1, 1, (3, 0)), (2, 1, (1, 2)), (2, 2, (0.5, -0.0)), (3, 1, (1, 0)), (4, 1, (0, 2))]
        right = {"trial_id": [7, 1 << 60], "state": ["partial", "ok"], "parameter_1": [3, 0], "parameter_2": [1, 2],
                 "parameter_3": exact([0.5, -0.0]), "parameter_4": [True, False], "parameter_5": [0, 2],
                 "objective": exact([1.0, 2.0])}
        for flags, feeds in ((0, b""), (1, u32(2) + b"{}")):
            with self.subTest(flags=flags):
                data = trials((7, 1 << 60), (8, 0), parameters, (1.0, 2.0), flags=flags, feeds=feeds)
                study = StudyFile(stream=io.BytesIO(data))
                self.assertEqual(json.dumps({name: exact(values) for name, values in study.columns.items()}),
                                 json.dumps(right))

    def test_a_file_cut_at_every_byte(self):
        data = (FILES / "study.warm").read_bytes()
        borders = [part.at for part in blocks(FILES / "study.warm")][1:]
        for size in range(len(data)):
            if size in borders:  # nothing in a study file says that more has to follow
                self.assertEqual(len(StudyFile(stream=io.BytesIO(data[:size])).columns["state"]), 3)
                continue
            with self.assertRaises(ResultFormatError, msg=f"cut at byte {size}") as caught:
                StudyFile(stream=io.BytesIO(data[:size]))
            self.assertEqual((caught.exception.at, caught.exception.reason), (size, "cut"), str(caught.exception))

    def test_every_byte_changed(self):
        """The file has no check sum: it is read or refused with the one class of error."""
        data = (FILES / "study.warm").read_bytes()
        for place in range(len(data)):
            for change in (bytes([data[place] ^ 1]), b"\xff" * 4, b"\xff" * 8):
                changed = (data[:place] + change + data[place + len(change):])[:len(data)]
                try:
                    StudyFile(stream=io.BytesIO(changed))
                except ResultFormatError:
                    pass
                except Exception as error:
                    self.fail(f"{change.hex()} at byte {place}: {error!r}")

    def test_faults(self):
        whole = (1, 1, (0,))
        good = trials((0,), (0,), [whole], (1.0,))
        first = 84  # the place of the numbers of the trials
        for what, data, at, reason in (
            ("a later version", trials((0,), (0,), [whole], (1.0,), version=3), 8, "version"),
            ("another flag", trials((0,), (0,), [whole], (1.0,), flags=2), 8, "version"),
            ("feeds that aren't there", trials((0,), (0,), [whole], (1.0,), flags=1), 12, "frame"),
            ("feeds that nothing speaks of", trials((0,), (0,), [whole], (1.0,), feeds=u32(0)), 12, "frame"),
            ("an unknown kind", trials((0,), (0,), [(5, 1, (0,))], (1.0,)), 80, "frame"),
            ("true as a double", trials((0,), (0,), [(3, 2, (1.0,))], (1.0,)), 80, "frame"),
            ("a trial too many", trials((0,), (0, 0), [whole], (1.0,)), 16, "frame"),
            ("another study", good + trials((1,), (0,), [whole], (1.0,), study=b"\1" * 32), len(good) + 32, "frame"),
            ("a trial twice", good + good, len(good) + first, "column"),
            ("the highest number", trials(((1 << 64) - 1,), (0,), [whole], (1.0,)), first, "column"),
            ("an unknown state", trials((0,), (9,), [whole], (1.0,)), first + 8, "column"),
            ("a negative place", trials((0,), (0,), [(1, 1, (-1,))], (1.0,)), first + 9, "column"),
            ("neither true nor false", trials((0,), (0,), [(3, 1, (2,))], (1.0,)), first + 9, "column"),
            ("a missing parameter", trials((0,), (0,), [(2, 2, (math.nan,))], (1.0,)), first + 9, "column"),
            ("an infinite objective", trials((0,), (0,), [whole], (-math.inf,)), first + 13, "column"),
            ("an empty state of the sampler", good + b"PFHSTATE" + u64(0), len(good) + 8, "frame"),
            ("no trial", b"PFHSTATE" + u64(5) + b"state", 21, "cut"),
            ("a result file", stored("small"), 0, "frame"),
        ):
            with self.subTest(what):
                with self.assertRaises(ResultFormatError) as caught:
                    StudyFile(stream=io.BytesIO(data))
                self.assertEqual((caught.exception.at, caught.exception.reason), (at, reason), str(caught.exception))


class Program(unittest.TestCase):
    def read(self, *arguments):
        made = subprocess.run([sys.executable, "-I", "-B", str(READER), *map(str, arguments)], capture_output=True)
        return made.returncode, made.stdout.decode("utf-8"), made.stderr.decode("utf-8")

    def assert_trades(self, text):
        with ResultFile(FILES / "small.pfr") as result:
            columns = result.tables["trades"]
        right = [["" if value is None else repr(float.fromhex(value)) if column.type == "f64?" else str(value)
                  for column, value in zip(columns, row)] for row in kept("small")["tables"]["trades"]]
        self.assertEqual(list(csv.reader(io.StringIO(text, newline=""))), [[column.name for column in columns], *right])

    def test_a_whole_file(self):
        path = FILES / "small.pfr"
        sizes = {part.kind: str(part.length) for part in blocks(path)}
        code, text, errors = self.read(path)
        self.assertEqual((code, errors), (0, ""))
        self.assertEqual([line.split() for line in text.splitlines()], [
            ["equity", "3", "rows", sizes["equity"], "bytes"], ["trades", "2", "rows", sizes["trades"], "bytes"],
            ["engine", "2.0.0"], ["converter", "2.0.0"], ["script", "ab" * 32]])
        code, text, errors = self.read(path, "trades")
        self.assertEqual((code, errors), (0, ""))
        self.assert_trades(text)
        code, text, errors = self.read(path, "events")
        self.assertEqual((code, text), (2, ""))
        self.assertIn("no table events in the file, it has equity, trades", errors)

    def test_a_cut_file(self):
        data = stored("small")[:-10]
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "cut.pfr"
            path.write_bytes(data)
            for table in ((), ("trades",)):
                code, text, errors = self.read(path, *table)
                self.assertEqual((code, text), (1, ""))
                self.assertIn(f"cut.pfr: byte {len(data)}: the file ends here", errors)
            code, text, errors = self.read("--no-check", path, "trades")
            self.assertEqual(code, 1)
            self.assert_trades(text)
            self.assertIn(f"byte {len(data)}: the file ends here", errors)
            self.assertIn("in front of it stand 3 rows of equity, 2 rows of trades", errors)


if __name__ == "__main__":
    unittest.main()
