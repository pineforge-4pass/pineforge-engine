#!/usr/bin/env python3
"""Read the small binary file that a run can leave, and the study files of the optimizer.

    from pineforge_result_file import ResultFile

    with ResultFile("run.pfr") as result:            # checks the whole file first
        print(result.engine, result.counts)
        for trade in result.rows("trades"):
            print(trade["entry_time"], trade["pnl"])

A file that isn't whole gives no value: ResultFormatError says at which byte it is wrong and what is wrong there. With
check=False a reader gets what stands right in such a file up to that place, and `fault` says where that is.

As a program:

    python3 pineforge_result_file.py FILE                check the file and say what is in it
    python3 pineforge_result_file.py FILE TABLE          print that table as CSV
    python3 pineforge_result_file.py --no-check FILE     take a file that was cut off as well

docs/pages/result-file.md describes the format. Nothing is needed but the standard library of Python 3.9 or later.
"""
from __future__ import annotations

import argparse
from array import array
import csv
import hashlib
from itertools import accumulate, repeat
import json
import math
import mmap
import os
import re
import struct
import sys
from typing import NamedTuple

__all__ = ["Block", "Column", "ResultCheck", "ResultFile", "ResultFormatError", "StudyFile", "blocks"]

# The first eight bytes of a block, and how many bytes at its beginning are the same in every block with that name.
_NAMES = {b"PFRESULT": 40, b"PFHWARM\0": 32, b"PFHSTATE": 16}
_TABLES = ("equity", "trades", "series", "events", "constant", "trace", "hashes", "trials")
_OTHERS = ("head", "report", "end")
_KIND = re.compile("[a-z]{1,8}")
_KEYS = ("schema", "version", "run_id", "engine", "tables", "origin")
_TYPES = ("i64", "i64?", "u64", "hex64", "bool", "f64", "f64?", "str", "str?")
_MOST_ROWS = 65536
_MOST_COLUMNS = 65536
_MOST_TABLES = 64
_GROUP = 128
_ALL = (1 << 64) - 1
_LOWEST = -(1 << 63)  # stands for a missing i64?
_MISSING = 0x7FF8000000000000  # the bits of a missing f64?
_EXACT = 1 << 53  # a double holds every whole number below it
_TENS = tuple(float(10 ** power) for power in range(23))
_PIECE = 1 << 20


class ResultFormatError(ValueError):
    """The file is wrong at byte `at`, and `what` says how.

    `reason` is one word for a program: cut (the file ends too early), behind (something stands behind its end), size (a
    block is longer than the caller takes), frame, version, head, table, column, report, end or sum.
    """

    def __init__(self, at, what, reason):
        super().__init__(at, what, reason)
        self.at, self.what, self.reason = at, what, reason

    def __str__(self):
        return f"byte {self.at}: {self.what}"


class Column(NamedTuple):
    """What the head of the file says about a column."""

    name: str
    type: str
    unit: str


# ---- the bytes of a file, block by block ----


def _contents(path, stream):
    """The whole file: mapped where that can be done, else read to its end."""
    if (path is None) == (stream is None):
        raise TypeError("give either a path or a stream")
    if stream is not None:
        return stream.read()
    with open(path, "rb") as file:
        try:
            return mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ)
        except (OSError, ValueError):  # an empty file, or a pipe that has a name
            return file.read()


class _Whole:
    """A file that lies in memory or is mapped."""

    def __init__(self, data):
        self.data = data

    def reach(self, at, size):
        """How many of the `size` bytes from `at` on the file has."""
        return min(size, len(self.data) - at)

    def take(self, at, size):
        return self.data[at:at + size]


class _Stream:
    """A file that comes through a pipe. It holds the bytes that were asked for last and nothing before them."""

    def __init__(self, stream):
        self.stream, self.at, self.held = stream, 0, b""

    def reach(self, at, size):
        parts = [self.held[at - self.at:]]
        have = len(parts[0])
        while have < size:
            part = self.stream.read(min(size - have, _PIECE))
            if not part:
                break
            parts.append(part)
            have += len(part)
        self.at, self.held = at, b"".join(parts)
        return min(size, have)

    def take(self, at, size):
        if at < self.at:
            raise ValueError("the stream has gone on, the bytes of this block are no longer held")
        return self.held[at - self.at:at - self.at + size]


class Block:
    """One block of a file: where it begins, what its first bytes say, and all of its bytes for whoever asks.

    `name` is PFRESULT, or PFHWARM and PFHSTATE in a study file; `kind` is empty there. A block of a pipe has its bytes
    until the next one is asked for.
    """

    __slots__ = ("at", "name", "version", "flags", "head", "length", "rows", "kind", "_source")

    def __init__(self, at, name, version, flags, head, length, rows, kind, source):
        self.at, self.name, self.version, self.flags = at, name, version, flags
        self.head, self.length, self.rows, self.kind = head, length, rows, kind
        self._source = source

    def __repr__(self):
        return (f"Block(at={self.at}, name={self.name!r}, kind={self.kind!r}, version={self.version}, "
                f"flags={self.flags}, head={self.head}, length={self.length}, rows={self.rows})")

    @property
    def data(self):
        """The whole block."""
        return self._source.take(self.at, self.length)

    @property
    def content(self):
        """The block without its head."""
        return self._source.take(self.at + self.head, self.length - self.head)

    def pieces(self):
        """The whole block in pieces, for one that nobody has to hold at once."""
        for start in range(self.at, self.at + self.length, _PIECE):
            yield self._source.take(start, min(_PIECE, self.at + self.length - start))


def _walk(source, most=None, check=None):
    at = 0
    while source.reach(at, 40):
        if check is not None and check.ended:
            raise ResultFormatError(at, "something stands behind the last block of the file", "behind")
        start = source.take(at, 40)
        same = _NAMES.get(start[:8])
        if same is None and len(start) >= 8:
            raise ResultFormatError(at, "no block of a result file or of a study file begins here", "frame")
        if same is None or len(start) < same:
            raise ResultFormatError(
                at + len(start), f"the file ends here, in the head of a block that begins at byte {at}", "cut")
        version = flags = rows = 0
        kind = ""
        if same == 16:
            head, length = 16, 16 + int.from_bytes(start[8:16], "little")
        else:
            version, flags, head, length, rows = struct.unpack_from("<HHIQQ", start, 8)
            if same == 40:
                kind = start[32:40].rstrip(b"\0").decode("latin-1")
                if not _KIND.fullmatch(kind):
                    raise ResultFormatError(at + 32, "the name of a kind has only small letters", "frame")
                if rows > _MOST_ROWS:
                    raise ResultFormatError(at + 24, f"a block of {rows} rows, more than {_MOST_ROWS}", "frame")
            if not rows:
                raise ResultFormatError(at + 24, "a block without rows", "frame")
            if not same <= head <= length:
                raise ResultFormatError(
                    at + 12, f"a head of {head} bytes doesn't fit a block of {length} bytes", "frame")
        name, step = start[:8].rstrip(b"\0").decode("ascii"), length
        if most is not None and length > most:
            if check is None or kind in _TABLES or kind in ("head", "end"):
                raise ResultFormatError(at + 16, f"a block of {length} bytes, longer than the {most} taken here", "size")
            step = most  # nobody has to see it as a whole, so it comes in pieces
        for place in range(at, at + length, step):
            size = min(step, at + length - place)
            there = source.reach(place, size)
            if there < size:
                raise ResultFormatError(
                    place + there, f"the file ends here, in a block of {length} bytes that begins at byte {at}", "cut")
            yield Block(place, name, version, flags, head, size, rows, kind, source)
            head = rows = 0
        at += length


def blocks(path=None, *, stream=None, most=None):
    """Every block of a result file or of a study file, in its order.

    Only the frames are looked at, not what stands in the blocks. From a stream one block after the other is read, and
    none that is longer than `most` bytes.
    """
    if stream is not None and path is None:
        return _walk(_Stream(stream), most)
    return _walk(_Whole(_contents(path, stream)), most)


# ---- texts and numbers ----


def _text(data, at, reason):
    try:
        return data.decode("utf-8")
    except UnicodeDecodeError as error:
        raise ResultFormatError(at + error.start, "a text that isn't UTF-8", reason) from None


def _no_number(word):
    raise ValueError(f"{word} is no number there")


def _json(text, at, reason, **options):
    try:
        return json.loads(text, parse_constant=_no_number, **options)
    except json.JSONDecodeError as error:
        raise ResultFormatError(at + len(text[:error.pos].encode("utf-8")), f"no JSON: {error.msg}", reason) from None
    except (ValueError, RecursionError) as error:
        raise ResultFormatError(at, f"no JSON: {error}", reason) from None


def _moved(values, beside):
    """Each double as many places further in the row of all doubles as the number beside it says."""
    if not any(beside):
        return values
    patterns = [pattern + (number >> 1 ^ -(number & 1))
                for pattern, number in zip(array("q", array("d", values).tobytes()), beside)]
    try:
        moved = array("q", patterns)
    except OverflowError:  # such a sum begins again on the other side of 2^64
        moved = array("Q", [pattern & _ALL for pattern in patterns])
    return array("d", moved.tobytes()).tolist()


class _Column:
    """Reads the parts of one column in their order.

    `at` and `end` are places in `data`, the bytes of the block, which begins at byte `base` of the file.
    """

    __slots__ = ("data", "base", "at", "end")

    def __init__(self, data, base, at, end):
        self.data, self.base, self.at, self.end = data, base, at, end

    def fault(self, at, what):
        return ResultFormatError(self.base + at, what, "column")

    def take(self, size):
        at = self.at
        if size > self.end - at:
            raise self.fault(at, "a column is shorter than what it says")
        self.at = at + size
        return self.data[at:at + size]

    def number(self, size, signed=False):
        return int.from_bytes(self.take(size), "little", signed=signed)

    def packed(self, count):
        """Whole numbers in groups of 128. All numbers of a group have the same width."""
        out = []
        while count > 0:
            size = min(count, _GROUP)
            count -= size
            at = self.at
            width = self.number(1)
            if not width:
                out += [0] * size
                continue
            if width > 64:
                raise self.fault(at, f"numbers of {width} bits, more than 64")
            used = size * width
            group = int.from_bytes(self.take((used + 7) // 8), "little")
            if group >> used:
                raise self.fault(self.at - 1, "set bits behind the last number of a group")
            last = (1 << width) - 1
            out += [group >> place & last for place in range(0, used, width)]
        return out

    def integers(self, count, signed, encodings=(0, 1, 2, 3)):
        """A list of whole numbers. Sums begin again on the other side of 2^64."""
        if not count:
            return []
        at = self.at
        encoding = self.number(1)
        if encoding not in encodings:
            raise self.fault(at, f"encoding {encoding}, which these whole numbers can't have")
        if encoding == 0:
            return list(struct.unpack(f"<{count}{'q' if signed else 'Q'}", self.take(8 * count)))
        first = self.number(8, True)
        if encoding == 1:
            out = [first + number for number in self.packed(count)]
        else:
            step = self.number(8, True)
            if encoding == 2:
                steps = [step + number for number in self.packed(count - 1)]
            elif count == 1 and step:
                raise self.fault(self.at - 8, "a step without a second value")
            else:
                changes = self.packed(count - 2)
                if any(changes):
                    steps = accumulate((number >> 1 ^ -(number & 1) for number in changes), initial=step)
                else:
                    steps = repeat(step, count - 1)
            out = list(accumulate(steps, initial=first))
        low, high = (_LOWEST, -_LOWEST - 1) if signed else (0, _ALL)
        if min(out) < low or max(out) > high:
            out = [((number - low) & _ALL) + low for number in out]
        return out

    def plain(self, count):
        """Doubles as they are, None for a missing one."""
        at = self.at
        data = self.take(8 * count)
        out = list(struct.unpack(f"<{count}d", data))
        if not all(map(math.isfinite, out)):
            for place, pattern in enumerate(struct.unpack(f"<{count}Q", data)):
                if not math.isfinite(out[place]):
                    if pattern != _MISSING:
                        raise self.fault(at + 8 * place, "a value that isn't finite")
                    out[place] = None
        return out

    def doubles(self, count):
        """A list of doubles, None for a missing one."""
        if not count:
            return []
        at = self.at
        encoding = self.number(1)
        if encoding == 0:
            return self.plain(count)
        if encoding != 4:
            raise self.fault(at, f"encoding {encoding}, which these doubles can't have")
        power = self.number(1)
        if power > 22:
            raise self.fault(at + 1, f"a division by 10^{power}, more than 10^22")
        missing = self.number(4)
        gone = self.packed(count) if missing else ()
        if missing and (max(gone) > 1 or sum(gone) != missing):
            raise self.fault(at + 2, f"{missing} missing rows, and marks that don't fit that number")
        there = count - missing
        at = self.at
        whole = self.integers(there, True, (1, 2, 3))
        if whole and not (-_EXACT < min(whole) and max(whole) < _EXACT):
            raise self.fault(at, "a whole number of more than 53 bits in front of its division")
        ten = _TENS[power]
        out = _moved([number / ten for number in whole], self.packed(there))
        last = -1
        for _ in range(self.number(4)):
            place = self.number(4)
            if not last < place < there:
                raise self.fault(self.at - 4, f"a value at place {place}, behind place {last} of {there}")
            out[place] = struct.unpack("<d", self.take(8))[0]
            last = place
        if not all(map(math.isfinite, out)):
            raise self.fault(at, "a value that isn't finite")
        if missing:
            rest = iter(out)
            out = [None if mark else next(rest) for mark in gone]
        return out

    def texts(self, count):
        """The texts of a column, None before them, and for each row the place of its text among them."""
        at = self.at
        encoding = self.number(1)
        if encoding != 6:
            raise self.fault(at, f"encoding {encoding}, which texts can't have")
        many = self.number(4)
        if many > count:
            raise self.fault(at + 1, f"{many} texts for {count} rows")
        texts = [None]
        for size in self.integers(many, False):
            at = self.at
            texts.append(_text(self.take(size), self.base + at, "column"))
        at = self.at
        places = self.packed(count)
        if max(places) > many:
            raise self.fault(at, f"a row with text {max(places)} of {many}")
        return texts, places


class _Rows:
    """One block of rows. A column is decoded when it is asked for, and again when it is asked for again."""

    def __init__(self, data, base, rows, types):
        ends = list(accumulate(struct.unpack_from(f"<{len(types)}I", data, 48), initial=48 + 4 * len(types)))
        if ends[-1] != len(data):
            raise ResultFormatError(
                base + 48, f"the columns end at byte {base + ends[-1]}, their block at byte {base + len(data)}", "frame")
        self.data, self.base, self.rows, self.types, self.ends = data, base, rows, types, ends
        self.kept = {}

    def column(self, number):
        """What a column holds: whole numbers; doubles, None for a missing one; or texts and the place of each row's."""
        source = _Column(self.data, self.base, self.ends[number], self.ends[number + 1])
        at, kind = source.at, self.types[number]
        if kind in ("f64", "f64?"):
            if number in self.kept:
                return self.kept[number]
            made = self._sum(source) if self._encoding(number) == 5 else source.doubles(self.rows)
            gone = kind == "f64" and None in made
        elif kind in ("str", "str?"):
            made = source.texts(self.rows)
            gone = kind == "str" and 0 in made[1]
        else:
            made = source.integers(self.rows, kind in ("i64", "i64?"))
            gone = False
            if kind == "bool" and max(made) > 1:
                raise source.fault(at, "a value that is neither true nor false")
        if gone:
            raise source.fault(at, "a missing value in a column that can't miss one")
        if source.at != source.end:
            raise source.fault(source.at, f"{source.end - source.at} bytes behind the last value of a column")
        return made

    def _encoding(self, number):
        begin, end = self.ends[number:number + 2]
        return self.data[begin] if begin < end else None

    def _sum(self, source):
        """Doubles that are the base of a run and the value of another column, except for the last bits."""
        at = source.at + 1
        source.take(1)
        other, runs = source.number(4), source.number(4)
        if other >= len(self.types) or self.types[other] not in ("f64", "f64?") or self._encoding(other) not in (0, 4):
            raise source.fault(at, f"a sum with column {other}, which can't be a part of one")
        if not 1 <= runs <= self.rows:
            raise source.fault(at + 4, f"{runs} runs in {self.rows} rows")
        at = source.at
        starts = source.integers(runs, False)
        if starts[0] or starts[-1] >= self.rows or any(a >= b for a, b in zip(starts, starts[1:])):
            raise source.fault(at, "runs that don't begin one behind the other, the first at row 0")
        at = source.at
        bases = source.doubles(runs)
        if None in bases:
            raise source.fault(at, "a run without a base")
        if other not in self.kept:
            self.kept = {other: self.column(other)}  # one of them, a block can have thousands of columns
        parts = self.kept[other]
        sums = []
        for base, start, end in zip(bases, starts, starts[1:] + [self.rows]):
            sums += [base + part for part in parts[start:end] if part is not None]
        at = source.at
        made = _moved(sums, source.packed(len(sums)))
        if not all(map(math.isfinite, made)):
            raise source.fault(at, "a value that isn't finite")
        if len(made) < self.rows:
            rest = iter(made)
            made = [None if part is None else next(rest) for part in parts]
        return made

    def values(self, number):
        """A column with a value for each row, None for a missing one."""
        kind, made = self.types[number], self.column(number)
        if kind in ("str", "str?"):
            texts, places = made
            return [texts[place] for place in places]
        if kind == "i64?" and _LOWEST in made:
            return [None if number == _LOWEST else number for number in made]
        if kind == "hex64":
            return ["%016x" % number for number in made]
        if kind == "bool":
            return [number == 1 for number in made]
        return made


# ---- a run's result file ----


class ResultCheck:
    """Checks a result file block by block. It keeps the head, the counts and the report, but no rows.

    read() gives each block of a stream when it has been checked, together with its rows, None for a block without rows.
    It holds one block at a time. Where the file is wrong, or ends too early, it raises a ResultFormatError; the file is
    whole when read() has come to its end.

    With `most` it holds no more than that many bytes of a block, and refuses rows in a longer one. A longer report, or a
    longer block of a later kind, comes in pieces: each is a Block with its own place and length, and from the second one
    on `head` and `rows` are 0. The check sum covers such a report, but it isn't looked into: `report` stays None then,
    and `report_text` is empty.
    """

    def __init__(self):
        self.head = None
        self.tables = {}
        self.report = None
        self.report_text = None
        self.sha256 = None  # the check sum of the first `end`, which the printed report names
        self._counts = {}  # for every table of the head, also for one that isn't known here
        self._more = None  # whether the last `end` says that something follows, None before the first one
        self._hash = hashlib.sha256()

    @property
    def counts(self):
        """The rows so far of each table."""
        return {table: self._counts[table] for table in self.tables}

    @property
    def ended(self):
        """Whether the last block of the file has come."""
        return self._more == 0

    def read(self, stream, most=None):
        return self._read(_Stream(stream), most)

    def _read(self, source, most=None):
        at = 0
        for block in _walk(source, most, self):
            yield block, self._add(block)
            at = block.at + block.length
        if not self.ended:
            raise ResultFormatError(at, "the file ends here without its last block", "cut")

    def _add(self, block):
        if not block.head:  # a further piece of a long block
            self._hash.update(block.data)
            return None
        at, kind = block.at, block.kind
        if block.name != "PFRESULT":
            raise ResultFormatError(at, "a block of a study file, not of a result file", "frame")
        if (self.head is None) != (kind == "head"):
            raise ResultFormatError(at + 32, "the head has to be the first block, and to stand there once", "head")
        if kind not in _TABLES and kind not in _OTHERS:
            for piece in block.pieces():
                self._hash.update(piece)
            if kind in self._counts:
                self._counts[kind] += block.rows
            return None
        if block.version != 1 or block.flags:
            raise ResultFormatError(
                at + 8, f"a block {kind} of version {block.version} with flags {block.flags}, this reader knows "
                "version 1 with flags 0", "version")
        data = block.data
        if block.head < 48:
            raise ResultFormatError(at + 12, f"a head of {block.head} bytes, less than 48", "frame")
        columns, zero = struct.unpack_from("<II", data, 40)
        if zero or block.head != 48 + 4 * columns:
            raise ResultFormatError(at + 40, f"{columns} columns don't fit a head of {block.head} bytes", "frame")
        rows = None
        if kind in _TABLES:
            rows = self._rows(block, data, columns)
        elif columns or block.rows != 1:
            raise ResultFormatError(at + 24, f"a block {kind} has one row and no columns", "frame")
        elif kind == "end":
            self._end(data, at)
            return None
        elif kind == "head":
            self._head(data, at)
        else:
            self._report(data, at)
        self._hash.update(data)
        return rows

    def _head(self, data, at):
        at += 48

        def need(right, what):
            if not right:
                raise ResultFormatError(at, what, "head")

        text = _text(data[48:], at, "head")
        pairs = _json(text, at, "head", object_pairs_hook=tuple)  # a dict would hide a name that stands twice
        names = tuple(name for name, _ in pairs) if isinstance(pairs, tuple) else ()
        need(names[:len(_KEYS)] == _KEYS and not set(names[len(_KEYS):]) & set(_KEYS),
             "a head has to begin with " + ", ".join(_KEYS) + ", and to name each of them once")
        head = json.loads(text)
        need(head["schema"] == "pineforge-result" and type(head["version"]) is int and head["version"] == 1,
             "a head of another schema or of another version")
        need(isinstance(head["run_id"], str) and isinstance(head["engine"], str), "a run_id or an engine that is no text")
        need(isinstance(head["origin"], dict), "an origin that is no object")
        need(isinstance(head["tables"], dict) and len(head["tables"]) <= _MOST_TABLES,
             f"tables that are no object of at most {_MOST_TABLES}")
        need(len(head["tables"]) == len(dict(pairs)["tables"]), "a table that the head names twice")
        tables = {}
        for table, entries in head["tables"].items():
            need(_KIND.fullmatch(table) and table not in _OTHERS, f"a table with the name {table!r}")
            if table not in _TABLES:
                continue  # its columns may be of types that nobody knows yet
            need(isinstance(entries, list), f"the columns of {table} are no list")
            tables[table] = made = []
            for entry in entries:
                need(isinstance(entry, list) and len(entry) in (3, 4) and all(isinstance(word, str) for word in entry[:3]),
                     f"a column of {table} isn't given as name, type and unit")
                name, kind, unit, *many = entry
                need(kind in _TYPES, f"the column {name!r} of {table} has the type {kind!r}")
                if many:
                    need(type(many[0]) is int and 0 <= many[0] <= _MOST_COLUMNS,
                         f"the column {name!r} of {table} stands for {many[0]!r} columns")
                    made += [Column(f"{name}{place}", kind, unit) for place in range(many[0])]
                else:
                    made.append(Column(name, kind, unit))
                need(len(made) <= _MOST_COLUMNS, f"{table} has more than {_MOST_COLUMNS} columns")
        self.head = head
        self.tables = {table: tuple(made) for table, made in tables.items()}
        self._counts = dict.fromkeys(head["tables"], 0)

    def _rows(self, block, data, columns):
        table = self.tables.get(block.kind)
        if table is None:
            raise ResultFormatError(block.at + 32, f"rows of {block.kind}, which the head doesn't name", "table")
        if columns != len(table):
            raise ResultFormatError(
                block.at + 40, f"{columns} columns of {block.kind}, the head names {len(table)}", "table")
        rows = _Rows(data, block.at, block.rows, [column.type for column in table])
        for number in range(columns):
            rows.column(number)
        self._counts[block.kind] += block.rows
        return rows

    def _report(self, data, at):
        if self.report_text is not None or self._more != 1:
            raise ResultFormatError(at + 32, "a report stands once, behind an end that says that more follows", "report")
        if len(data) < int.from_bytes(data[16:24], "little"):  # the first piece of a long one
            self.report_text = ""
            return
        text = _text(data[48:], at + 48, "report")
        self.report = _json(text, at + 48, "report")
        self.report_text = text

    def _end(self, data, at):
        size = 88 + 16 * len(self._counts)
        if len(data) != size:
            raise ResultFormatError(
                at + 16, f"an end of {len(data)} bytes, with {len(self._counts)} tables it has {size}", "end")
        more, tables = struct.unpack_from("<II", data, 48)
        if more > 1 or tables != len(self._counts):
            raise ResultFormatError(
                at + 48, f"an end with the mark {more} and {tables} tables, the head names {len(self._counts)}", "end")
        for place, (table, rows) in enumerate(self._counts.items()):
            kind, count = struct.unpack_from("<8sQ", data, 56 + 16 * place)
            if kind != table.encode("ascii").ljust(8, b"\0"):
                raise ResultFormatError(at + 56 + 16 * place, f"the end doesn't name {table} here", "end")
            if count != rows:
                raise ResultFormatError(
                    at + 64 + 16 * place, f"the end counts {count} rows of {table}, the file has {rows}", "end")
        self._hash.update(data[:-32])
        made = self._hash.digest()
        if made != data[-32:]:
            raise ResultFormatError(at + size - 32, "the check sum isn't that of the bytes in front of it", "sum")
        self._hash = hashlib.sha256(made)
        self._more = more
        if self.sha256 is None:
            self.sha256 = made.hex()


class ResultFile:
    """A run's result file. It is checked as a whole before it gives any value.

    `head` is what the first block says, `engine`, `run_id` and `origin` are parts of it. `tables` has the columns of each
    table, `counts` its number of rows. `report` is the printed report, None without one, and `report_text` its text.
    `sha256` is the check sum that the printed report names. `kinds_not_known` has the kind of each block that was passed
    over because a later version made it.

    With check=False a file that isn't right is read up to the first fault. `fault` is that fault then, and the counts are
    those of the rows before it, which no check sum covers. In a whole file `fault` is None.
    """

    def __init__(self, path=None, *, stream=None, check=True):
        self._data = _contents(path, stream)
        self._blocks = {}
        self.kinds_not_known = []
        self.fault = None
        checked = ResultCheck()
        try:
            for block, rows in checked._read(_Whole(self._data)):
                if rows is not None:
                    self._blocks.setdefault(block.kind, []).append(block)
                elif block.kind not in _OTHERS:
                    self.kinds_not_known.append(block.kind)
        except ResultFormatError as fault:
            if check:
                self.close()
                raise
            self.fault = fault.with_traceback(None)
        self.head = checked.head
        self.engine, self.run_id, self.origin = (
            (None, None, {}) if self.head is None else (self.head["engine"], self.head["run_id"], self.head["origin"]))
        self.tables, self.counts = checked.tables, checked.counts
        self.report, self.report_text, self.sha256 = checked.report, checked.report_text, checked.sha256

    def close(self):
        if isinstance(self._data, mmap.mmap):
            self._data.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def rows(self, table):
        """The rows of a table, each as a dict: the name of a column -> its value, None for a missing one."""
        names = self._names(table)
        return (dict(zip(names, row)) for rows in self._read(table)
                for row in (zip(*map(rows.values, range(len(names)))) if names else repeat((), rows.rows)))

    def columns(self, table):
        """The columns of a table, for each of its blocks a dict: the name of a column -> the list of its values."""
        names = self._names(table)
        return ({name: rows.values(number) for number, name in enumerate(names)} for rows in self._read(table))

    def size(self, table):
        """The bytes that a table takes in the file."""
        self._names(table)
        return sum(block.length for block in self._blocks.get(table, ()))

    def _names(self, table):
        if table not in self.tables:
            raise KeyError(f"no table {table} in this file, it has {', '.join(self.tables) or 'none'}")
        return [column.name for column in self.tables[table]]

    def _read(self, table):
        types = [column.type for column in self.tables[table]]
        return (_Rows(block.data, block.at, block.rows, types) for block in self._blocks.get(table, ()))


# ---- the optimizer's study file ----


class StudyFile:
    """The trials in a study file, by column.

    `columns` holds the values of all trials: `trial_id`, `state` by its name, the parameters, `objective`, then
    `constraint_1` and so on; None stands for a missing number. The parameters have the names in `parameter_names`, which
    the file knows only by their alphabetical order, or else `parameter_1` and so on. An integer, a stepped or a chosen
    parameter comes as its place in the grid or among the choices; only the study itself knows what stands there.
    `state_blocks` has the texts of the sampler's states that stand between the trials.
    """

    STATES = ("ok", "constraint_violation", "engine_error", "objective_error", "constraint_error", "trial_error",
              "trial_timeout", "pruned", "partial")
    _FORMS = {(1, 1): 4, (2, 1): 4, (2, 2): 8, (3, 1): 4, (4, 1): 4}  # kind and encoding -> bytes of a value

    def __init__(self, path=None, parameter_names=None, *, stream=None):
        self.columns = {}
        self.state_blocks = []
        self._study = None
        self._trials = set()
        self._given = None if parameter_names is None else sorted(parameter_names)
        data = _contents(path, stream)
        at = 0
        try:
            for block in _walk(_Whole(data)):
                if block.name == "PFHSTATE":
                    if not 16 < block.length <= 16 + (16 << 20):
                        raise ResultFormatError(block.at + 8, "a sampler's state of no byte or of more than 16 MiB", "frame")
                    self.state_blocks.append(_text(block.content, block.at + 16, "column"))
                elif block.name == "PFHWARM":
                    self._add(block, block.data)
                else:
                    raise ResultFormatError(block.at, "a block of a result file, not of a study file", "frame")
                at = block.at + block.length
            if self._study is None:
                raise ResultFormatError(at, "the file ends here without a trial", "cut")
        finally:
            if isinstance(data, mmap.mmap):
                data.close()

    def _add(self, block, data):
        at, rows = block.at, block.rows
        if block.version != 2 or block.flags > 1:
            raise ResultFormatError(
                at + 8, f"trials of version {block.version} with flags {block.flags}, this reader knows version 2 with "
                "flags 0 or 1", "version")
        if block.head < 80:
            raise ResultFormatError(at + 12, f"a head of {block.head} bytes, less than 80", "frame")
        parameters, objectives, constraints, zero = struct.unpack_from("<4I", data, 32)
        if objectives != 1 or zero:
            raise ResultFormatError(at + 36, "a study file has one objective, and a zero behind the counts", "frame")
        head = 80 + 4 * parameters
        if block.flags:  # behind the parameters stands a text about the feeds of other symbols, its length in front of it
            head += 4 + (int.from_bytes(data[head:head + 4], "little") if head + 4 <= block.head else 0)
        if block.head != head:
            raise ResultFormatError(at + 12, f"a head of {block.head} bytes, its parameters need {head}", "frame")
        forms = [struct.unpack_from("<BBH", data, 80 + 4 * place) for place in range(parameters)]
        for place, (kind, encoding, nothing) in enumerate(forms):
            if (kind, encoding) not in self._FORMS or nothing:
                raise ResultFormatError(at + 80 + 4 * place, f"a parameter of kind {kind} in encoding {encoding}", "frame")
        width = 8 + 1 + sum(self._FORMS[form[:2]] for form in forms) + 8 + 8 * constraints
        if block.length != head + rows * width:
            raise ResultFormatError(
                at + 16, f"a block of {block.length} bytes, its {rows} trials need {head + rows * width}", "frame")
        study = data[48:80], forms, constraints
        if self._study is None:
            self._study = study
            self._name(parameters, constraints)
        elif self._study != study:
            raise ResultFormatError(at + 32, "trials of another study than those in front of them", "frame")
        source = _Column(data, at, head, block.length)
        self._take(source, rows, forms)

    def _name(self, parameters, constraints):
        names = self._given
        if names is None:
            names = [f"parameter_{place + 1}" for place in range(parameters)]
        elif len(names) != parameters:
            raise ValueError(f"{len(names)} names for the {parameters} parameters of the study")
        names = ["trial_id", "state", *names, "objective", *(f"constraint_{place + 1}" for place in range(constraints))]
        self.columns = {name: [] for name in names}
        if len(self.columns) != len(names):
            raise ValueError("two columns would have the same name: " + ", ".join(names))

    def _take(self, source, rows, forms):
        columns = iter(self.columns.values())
        at = source.at
        trials = struct.unpack(f"<{rows}Q", source.take(8 * rows))
        count = len(self._trials) + rows
        self._trials.update(trials)
        if len(self._trials) != count or max(trials) == _ALL:
            raise source.fault(at, "a trial's number that stands twice, or the highest one, which no trial has")
        next(columns).extend(trials)
        at = source.at
        states = source.take(rows)
        if max(states) >= len(self.STATES):
            raise source.fault(at, f"a trial in state {max(states)}, which has no name")
        next(columns).extend(self.STATES[state] for state in states)
        for kind, encoding, _ in forms:
            at = source.at
            if encoding == 2:
                values = source.plain(rows)
                right = None not in values
            else:
                values = struct.unpack(f"<{rows}i", source.take(4 * rows))
                right = min(values) >= 0 and (kind != 3 or max(values) <= 1)
                if kind == 3:
                    values = [value == 1 for value in values]
            if not right:
                raise source.fault(at, "a parameter with a value that it can't have")
            next(columns).extend(values)
        for column in columns:
            column.extend(source.plain(rows))


# ---- the program ----


def _show(result):
    for table in result.tables:
        print(f"{table:<10}{result.counts[table]:>10} rows{result.size(table):>12} bytes")
    made = result.origin.get("codegen")
    made = made if isinstance(made, dict) else {}
    print("engine   ", result.engine)
    print("converter", made.get("version", "not named"))
    print("script   ", made.get("generated_cpp_sha256", "not named"))


def _print(result, table):
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(column.name for column in result.tables[table])
    for columns in result.columns(table):
        writer.writerows(zip(*columns.values()))


def main(arguments=None):
    parser = argparse.ArgumentParser(description="Check a run's result file and say what is in it, or print a table of it.")
    parser.add_argument("file", help="the result file")
    parser.add_argument("table", nargs="?", help="print this table as CSV, for example trades")
    parser.add_argument("--no-check", action="store_true",
                        help="read a file that was cut off as well, as far as it is right; the exit code is still 1")
    options = parser.parse_args(arguments)
    sys.stdout.reconfigure(encoding="utf-8", errors="backslashreplace")
    try:
        with ResultFile(options.file, check=not options.no_check) as result:
            if options.table is None:
                _show(result)
            elif options.table in result.tables:
                _print(result, options.table)
            elif result.fault is None:
                parser.error(f"no table {options.table} in the file, it has {', '.join(result.tables)}")
            sys.stdout.flush()
    except BrokenPipeError:  # the reader of the output has seen enough, `head` for example
        os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())
        return 1
    except (OSError, ResultFormatError) as error:
        print(f"{options.file}: {error}", file=sys.stderr)
        return 1
    if result.fault is not None:
        counts = ", ".join(f"{rows} rows of {table}" for table, rows in result.counts.items())
        print(f"{options.file}: {result.fault}; in front of it stand {counts or 'no rows'}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
