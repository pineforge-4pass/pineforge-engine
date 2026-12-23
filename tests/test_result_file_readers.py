#!/usr/bin/env python3
"""Both readers of a run's result file give the same values, bit for bit, and refuse the same files at the same byte.

    python3 test_result_file_readers.py PROGRAM [TEST ...]

PROGRAM is the built test_result_file, which says what the reader in C gives from a file. The files are those of
test_result_file.py: whatever is cut, changed or put together there goes through both readers here, so that a new fault
is written down once.
"""
from __future__ import annotations

import io
import json
import struct
import subprocess
import sys
import unittest

import test_result_file as python
from pineforge_result_file import ResultCheck, ResultFormatError, blocks

PROGRAM = None  # the first argument, and then the running program


def shown(column, values):
    """The values of a column as the program prints them: doubles by their pattern, texts by their bytes."""
    if column.type in ("f64", "f64?"):
        return [None if value is None else struct.pack(">d", value).hex() for value in values]
    if column.type in ("str", "str?"):
        return [None if value is None else value.encode("utf-8").hex() for value in values]
    return values


def read_in_python(data):
    """The fault of a file, and everything that stands in it up to there, in the words of the program."""
    frames, walked = [], ["ok", len(data)]
    try:
        for part in blocks(stream=io.BytesIO(data)):
            frames.append([part.at, part.name, part.kind, part.version, part.flags, part.head, part.length, part.rows])
    except ResultFormatError as error:
        walked = [error.reason, error.at]
    check, parts, fault = ResultCheck(), {}, None
    try:
        for part, rows in check.read(io.BytesIO(data)):
            if rows is not None:
                columns = check.tables[part.kind]
                parts.setdefault(part.kind, []).append(
                    [shown(column, rows.values(place)) for place, column in enumerate(columns)])
    except ResultFormatError as error:
        fault = error
    found = ["ok", len(data)] if fault is None else [fault.reason, fault.at]
    head = check.head or dict.fromkeys(("engine", "run_id", "origin"))
    return fault, {
        "blocks": frames, "walked": walked, "opened": [*found, len(data) if fault is None else 0], "fault": found,
        "engine": head["engine"], "run_id": head["run_id"], "origin": head["origin"], "report": check.report_text,
        "sha256": check.sha256 or "",
        "tables": [[table, check.counts[table], [list(column) for column in columns], parts.get(table, [])]
                   for table, columns in check.tables.items()]}


def read_in_c(data):
    PROGRAM.stdin.write(struct.pack("<I", len(data)) + data)
    PROGRAM.stdin.flush()
    line = PROGRAM.stdout.readline()
    if not line:
        raise AssertionError(f"the program ended with {PROGRAM.wait()}")
    answer = json.loads(line)
    for key in ("origin", "report"):
        if answer[key] is not None:
            answer[key] = bytes.fromhex(answer[key]).decode("utf-8")
    answer["origin"] = answer["origin"] and json.loads(answer["origin"])
    return answer


def without_places_in_json(answer):
    """Text that isn't JSON can be wrong at another byte for each reader, so that the beginning of it stands for all."""
    for key in ("opened", "fault"):
        reason, at, *rest = answer[key]
        if reason in ("head", "report"):
            begin = max(part[0] for part in answer["blocks"] if part[0] < at) + 48
            answer[key] = [reason, min(at, begin), *rest]
    return answer


def first_difference(right, found, place="the file"):
    if isinstance(right, dict) and isinstance(found, dict) and right.keys() == found.keys():
        parts = [(key, right[key], found[key]) for key in right]
    elif isinstance(right, list) and isinstance(found, list) and len(right) == len(found):
        parts = [(number, *both) for number, both in enumerate(zip(right, found))]
    else:
        return f"{place}: {str(right)[:200]} in Python, {str(found)[:200]} in C"
    return next(first_difference(one, other, f"{place}, {key}") for key, one, other in parts if one != other)


def fault_in_both(data):
    """What fault_of() of the other test gives, when both readers agree about the file."""
    fault, right = read_in_python(data)
    right, found = without_places_in_json(right), without_places_in_json(read_in_c(data))
    if right != found:
        raise AssertionError(first_difference(right, found))
    return fault


def setUpModule():
    global PROGRAM
    PROGRAM = subprocess.Popen([PROGRAM, "--print"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    python.fault_of = fault_in_both  # the tests of the other file ask it for every file that they make


def tearDownModule():
    PROGRAM.stdin.close()
    PROGRAM.stdout.close()
    if PROGRAM.wait():
        raise AssertionError(f"the program ended with {PROGRAM.returncode}")


class SmallFiles(unittest.TestCase):
    test_the_trials_of_a_study = python.SmallFiles.test_the_trials_of_a_study
    test_a_file_cut_at_every_byte = python.SmallFiles.test_a_file_cut_at_every_byte
    test_every_byte_changed = python.SmallFiles.test_every_byte_changed
    test_every_byte_changed_behind_a_right_check_sum = python.SmallFiles.test_every_byte_changed_behind_a_right_check_sum

    def test_every_value(self):
        for name in python.NAMES:
            with self.subTest(name):
                self.assertIsNone(fault_in_both(python.stored(name)))

    def test_a_check_sum_over_every_length(self):
        """SHA-256 takes 64 bytes at a time, and its last bytes need a part more or less."""
        for size in range(64):
            with self.subTest(size=size):
                self.assertIsNone(fault_in_both(python.ended(python.head({}, run_id="x" * size), {})))

    def test_the_blocks_of_a_study_file(self):
        """No such file is a result file, but both readers walk over its blocks in the same way."""
        data = (python.FILES / "study.warm").read_bytes()
        first = next(blocks(python.FILES / "study.warm")).length
        for size in range(len(data) + 1):
            self.assertEqual(fault_in_both(data[:size]).at, size if size < first else 0, f"cut at byte {size}")
        for place in range(len(data)):
            for change in (bytes([data[place] ^ 1]), b"\xff" * 4, b"\xff" * 8):
                changed = (data[:place] + change + data[place + len(change):])[:len(data)]
                self.assertIsNotNone(fault_in_both(changed), f"{change.hex()} at byte {place}")


class Faults(python.Faults):
    """Every fault that test_result_file.py puts into a file."""


if __name__ == "__main__":
    PROGRAM = sys.argv.pop(1)
    unittest.main()
