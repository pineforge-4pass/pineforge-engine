# SPDX-License-Identifier: Apache-2.0
"""The report of a run that calculates at every tick of history, in pineforge-run and docker/run_json.py.

The run's warnings hold a list with a row for each chart bar then. The case "memory" allows a
tenfold run no more than its bars need. The case "bytes" compares the list with the one from a
library that gives the warnings only as a whole. The case "closed" compares it with the one from
the closed profile, which creates no file. The case "descriptor" does so with such a run whose
rows go to a descriptor. Its caller reads all of them before it reads the report. The case
"result_file" sends a result file there, so the list is written twice, once in that file.
"""
import ctypes
import fcntl
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import threading

from kept_pages import compares_memory
from test_batch_aux_security import HEADER, MINUTE, START
from test_batch_memory_limit import FIXED_CLOCK, RUN_JSON, VARIABLE, launch
from test_batch_memory_peak import measured
from test_batch_result_file import blocks

sys.path.insert(0, str(RUN_JSON.parent))
from pf_bars import convert_csv

FEW, MANY = 2_000, 20_000
MIB = 1 << 20
# The engine's stores keep small windows then, which the short run fills too.
STORES = MIB
# The 18,000 bars more take 48 bytes each in the program and at most 48 in the two curves,
# 1.7 MB together. Their rows are at least 480 bytes of text each, 8.6 MB: that must not fit.
ROOM = 6 * MIB
AREA = 128 * MIB
FUNCTION = "strategy_write_run_warnings_v1"
# Open, high, low and close. The report writes 0.00001234 as 1.234e-05 and 100000 as 100000.0;
# the engine's own text has 1e+05 for the second.
SMALL = ("0.00001234", "0.00001236", "0.0000123", "0.00001232")
LARGE = ("100000", "100002.5", "99999", "100001")
# The closed profile takes its area on descriptor 5, with a size that cannot change.
CLOSED = """import ctypes, fcntl, os, sys
area = ctypes.CDLL(None).memfd_create(b"area", 2)  # 2: the size can be sealed
os.ftruncate(area, int(sys.argv[1]))
fcntl.fcntl(area, 1033, 7)  # seal it: not larger, not smaller, no other seal
os.dup2(area, 5)
os.execv(sys.argv[2], sys.argv[2:])
"""
CLOSED_SETTINGS = {"PF_SCRATCH_ARENA_FD": "5", "PF_SCRATCH_ARENA_BYTES": str(AREA)}


def chart(work, count, *prices):
    source, binary = work / f"{count}.csv", work / f"{count}.bin"
    source.write_text(HEADER + "".join(
        f"{START + i * 5 * MINUTE},{','.join(prices[i % len(prices)])},1\n" for i in range(count)),
        encoding="utf-8")
    convert_csv(source, binary, symbol="chart", tf="5")
    return ["--ohlcv-bin", binary, "--input-tf", "5", "--script-tf", "5"]


def rows_of(warnings, count):
    """The rows of the list, when the run is the one this test is about."""
    # expectation corrected: 2 -> 3, because the run names the facts that it takes by default
    assert [warning["code"] for warning in warnings] == [
        "currency_conversion_rate_unavailable", "symbol_facts_by_default",
        "history_tick_coverage"], f"NOT COMPARED: {warnings!r:.2000}"
    # The strategy gives the hours, zone and tick. SymInfo supplies the rest.
    assert warnings[1]["args"]["facts"] == {"pointvalue": 1, "currency": "USD"}
    rows = warnings[2]["args"]["rows"]
    assert len(rows) == count and all(len(row["observations"]) == 4 for row in rows), \
        f"NOT COMPARED: {len(rows)} rows for {count} bars, the first is {rows[:1]}"
    return rows


def warnings_of(report, count):
    """The warnings of a report, byte for byte."""
    report, name = report.decode("ascii"), '"warnings":'
    start = report.index(name) + len(name)
    warnings, end = json.JSONDecoder().raw_decode(report, start)
    rows_of(warnings, count)
    return report[start:end]


def warnings_text(command, count, extra=()):
    return warnings_of(launch(command, 0, STORES, {**FIXED_CLOCK, **dict(extra)}), count)


def same_bytes(host, work, module, whole):
    assert hasattr(ctypes.CDLL(str(module)), FUNCTION) and not hasattr(ctypes.CDLL(str(whole)), FUNCTION), \
        f"NOT COMPARED: one library must have {FUNCTION} and the other must not"
    request = [*chart(work, 200, SMALL, LARGE), "--spill-dir", work]
    pieces, at_once = (warnings_text([*host, "--so", library, *request], 200) for library in (module, whole))
    assert pieces == at_once, f"\n{pieces[:3000]}\n{at_once[:3000]}"
    for part in (r'"from":"\u00e9"', ",1.234e-05]", ",100000.0]"):
        assert part in pieces, f"{part} is missing: {pieces[:3000]}"


def in_closed_profile(command):
    return [sys.executable, "-I", "-S", "-c", CLOSED, str(AREA), *command, "--profile", "jailed"]


def same_in_closed_profile(host, work, module):
    command = [*host, "--so", module, *chart(work, 200, SMALL, LARGE)]
    ordinary = warnings_text([*command, "--spill-dir", work], 200)
    closed = warnings_text(in_closed_profile(command), 200, CLOSED_SETTINGS)
    assert closed == ordinary, f"\n{closed[:3000]}\n{ordinary[:3000]}"


def rows_and_report(command, settings, ends):
    """The rows of a run, which its caller reads from a descriptor to their end, and then its report."""
    env = {key: value for key, value in os.environ.items() if not key.startswith(("PINEFORGE_", "PF_"))}
    reader, end = ends
    writer = fcntl.fcntl(end, fcntl.F_DUPFD_CLOEXEC, 10)  # not 5, which is for the area
    os.close(end)
    with subprocess.Popen([*command, "--report-sink-fd", str(writer)], env={**env, **settings},
                          pass_fds=[writer], stdout=subprocess.PIPE, stderr=subprocess.PIPE) as run:
        os.close(writer)
        # A run that writes its report with the descriptor still open would never end.
        stop = threading.Timer(60, run.kill)
        stop.start()
        with open(reader, "rb") as source:
            rows = source.read()
        report, errors = run.communicate()
        stop.cancel()
    assert run.returncode == 0, \
        f"exit {run.returncode}, rows {rows[:1000]}, report {report[:1000]}, errors {errors[-1000:]}"
    return rows, report


def same_beside_a_descriptor(host, work, module):
    command = [*host, "--so", module, *chart(work, 200, SMALL, LARGE)]
    ordinary = warnings_text([*command, "--spill-dir", work], 200)
    assert len(ordinary) > 1 << 16, f"NOT COMPARED: a pipe holds all {len(ordinary)} bytes of the list"
    rows, report = rows_and_report(
        in_closed_profile(command), {**CLOSED_SETTINGS, VARIABLE: str(STORES)}, os.pipe())
    assert b'["E",' in rows, f"NOT COMPARED: {rows[:1000]}"
    beside = warnings_of(report, 200)
    assert beside == ordinary, f"\n{beside[:3000]}\n{ordinary[:3000]}"


def same_in_a_result_file(host, work, module):
    command = [*host, "--so", module, *chart(work, 200, SMALL, LARGE)]
    ordinary = warnings_text([*command, "--spill-dir", work], 200)
    # This socket holds a few KiB and then refuses to take more. The program inherits both settings.
    reader, end = socket.socketpair()
    end.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4096)
    end.setblocking(False)
    data, report = rows_and_report(
        [*in_closed_profile(command), "--report-sink-format", "2"],
        {**CLOSED_SETTINGS, VARIABLE: str(STORES)}, (reader.detach(), end.detach()))
    kind, _, copy, _ = blocks(data)[-2]
    assert (kind, copy) == ("report", report), f"\n{kind} {copy[:3000]}\n{report[:3000]}"
    told = warnings_of(report, 200)
    assert told == ordinary, f"\n{told[:3000]}\n{ordinary[:3000]}"


def same_memory(host, work, module):
    peaks = {}
    for count in (FEW, MANY):
        report, peaks[count], _ = measured(
            [*host, "--so", module, *chart(work, count, SMALL), "--spill-dir", work], work, STORES)
        rows_of(report["diagnostics"]["warnings"], count)
    figures = f"highest use by number of bars {peaks}, room for {MANY - FEW} bars more {ROOM}"
    if compares_memory(figures):
        assert peaks[MANY] - peaks[FEW] <= ROOM, figures


if __name__ == "__main__":
    case, program, runner, *modules = sys.argv[1:]
    host = {"runner": [runner], "harness": [sys.executable, "-B", RUN_JSON]}[program]
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        {"bytes": same_bytes, "closed": same_in_closed_profile, "descriptor": same_beside_a_descriptor,
         "result_file": same_in_a_result_file, "memory": same_memory}[case](
             host, Path(directory), *map(Path, modules))
