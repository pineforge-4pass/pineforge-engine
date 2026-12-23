# SPDX-License-Identifier: Apache-2.0
"""A run that is written as blocks loses nothing: every value is that of the same run written as text.

usage: test_result_file_runs.py CASE pineforge-run STRATEGY PLANNER

The same library runs over the same bars in both programs, into a file and into a stream that another process reads.
"""
from __future__ import annotations

from collections import Counter
import hashlib
import io
import json
import os
from pathlib import Path
import struct
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "docker"))

from pf_sink import SinkReader
from pineforge_result_file import ResultFile
from test_batch_aux_security import HEADER, MINUTE, START
import test_native_run_bytes as proof

TABLES = {"E": "equity", "T": "trades", "O": "series", "V": "events", "K": "constant", "X": "trace", "H": "hashes"}
OPEN_AT_END, MESSAGE = 14, -1  # their places in a trade and in an event
MOST_ROWS = 4096  # of a block, as the engine writes it
WINDOW = START + 105 * MINUTE
# The bars, the options of the program, what the strategy is told, and what the text has to show for the case to be one.
CASES = {
    "trades": (700, [], {}, lambda rows: len(rows["trades"]) > 200 and not rows["trades"][-1][OPEN_AT_END]),
    "no_trade": (50, [], {"TEST_NO_TRADE": "1"}, lambda rows: rows["equity"] and not rows["trades"]),
    "open_trade": (143, [], {}, lambda rows: rows["trades"][-1][OPEN_AT_END]),
    "outputs": (300, ["--outputs"], {}, lambda rows: rows["series"] and rows["constant"] and "cut \ufffd" in
                [event[MESSAGE] for event in rows["events"]]),
    "window": (400, ["--report-policy", "selected-window/v1", "--fed-start-ms", START, "--window-start-ms", WINDOW,
                     "--window-end-ms", START + 400 * MINUTE, "--preroll-bars", 20], {},
               lambda rows: rows["trades"] and rows["equity"][0][0] == WINDOW),
    "trace_and_hashes": (300, [], {"TEST_TRACE": "1"}, lambda rows: rows["trace"] and rows["hashes"]),
    "many_rows": (10_500, ["--outputs"], {"TEST_TRACE": "1"},
                  lambda rows: all(len(kept) > MOST_ROWS for table, kept in rows.items() if table != "constant")),
}


def write_chart(path, bars):
    """Made-up prices with two decimals, up and down around 100."""
    lines, close = [HEADER], 10_000
    for bar in range(bars):
        opened, close = close, close + bar * 41 % 101 - 50
        high, low = max(opened, close) + bar * 31 % 17, min(opened, close) - bar * 13 % 19
        lines.append(f"{START + bar * MINUTE},{opened / 100},{high / 100},{low / 100},{close / 100},{1 + bar % 40}\n")
    path.write_text("".join(lines), encoding="utf-8")


def launch(program, options, place, form, stream):
    """One run with a clock that is set by hand. Gives what it wrote, and what it printed."""
    target = [] if stream else ["--report-sink", "run.out"]
    status, _ = proof.capture_release(program, [*options, "--report-sink-format", str(form), *target], place,
                                      inherited=stream)
    printed = (place / "stdout.json").read_bytes()
    assert status == 0, f"NOT COMPARED: {place.name} ended with {status}: {printed[:2000]!r} " \
                        f"{(place / 'stderr.txt').read_bytes()[-2000:]!r}"
    return (place / ("sink.ndjson" if stream else "run.out")).read_bytes(), printed


def same_bytes(what, native, python):
    if native != python:
        at = next((place for place, (one, other) in enumerate(zip(native, python)) if one != other),
                  min(len(native), len(python)))
        raise AssertionError(f"{what}: {len(native)} bytes of pineforge-run and {len(python)} of run_json.py differ at "
                             f"byte {at}: {native[max(at - 60, 0):at + 60]!r} / {python[max(at - 60, 0):at + 60]!r}")


def read_text(data):
    """The columns and the rows of the text form by table, and its first line."""
    with SinkReader(stream=io.BytesIO(data)) as reader:
        records = {TABLES[record["type"]]: record for record in reader.header["records"]}
        columns = {table: tuple(zip(record["fields"], record["types"], record["units"]))
                   for table, record in records.items()}
        rows = {table: [] for table in records}
        for record in reader:
            rows[TABLES[record.tag]].append(record.values)
        return columns, rows, reader.header


def exact(values):
    """Doubles by their bits and texts by their bytes, so that only the same value is equal."""
    return [struct.pack("<d", value) if isinstance(value, float) else
            (type(value), value.encode() if isinstance(value, str) else value) for value in values]


def compare(result, printed, text, as_text):
    """`result` is a run as blocks, which printed `printed`; `text` and `as_text` are the same of the run as text."""
    columns, rows, header = read_text(text)
    assert (result.engine, result.run_id) == (header["engine"], header["run_id"]), result.head
    assert (list(result.tables), result.tables) == (list(columns), columns), result.head
    assert result.counts == {table: len(kept) for table, kept in rows.items()}, result.counts
    for table, kept in rows.items():
        for number, (left, right) in enumerate(zip(kept, result.rows(table))):
            assert exact(left) == exact(right.values()), f"row {number} of {table}: text {left}, blocks {right}"
    assert result.report_text.encode() == printed, "the file has another report than the one that was printed"
    report, before = json.loads(printed), json.loads(as_text)
    # The report doesn't name a stream of text. It names a result file in a stream too, without a path:
    # "The printed report names the check sum of the first one" (docs/pages/result-file.md).
    sink = before.pop("report_sink", {"run_id": result.run_id})
    sink.update(schema="pineforge-result", version=1, counts=result.counts, sha256=result.sha256)
    assert report.pop("report_sink", None) == sink, (printed, sink)
    assert json.dumps(report) == json.dumps(before), (printed, as_text)
    made = report["fingerprint"]["provenance"]
    assert result.origin == {"codegen": made["codegen"], "feed": made["feed"]}, result.origin


def show_sizes(result, data, printed, text):
    lines = Counter()
    for line in text.splitlines(keepends=True):
        lines[TABLES.get(line[2:3].decode())] += len(line)
    print(f"{len(text)} bytes as text; {len(data)} as blocks, {len(printed)} of them for the printed report")
    for table, rows in result.counts.items():
        print(f"{table:<10}{rows:>8} rows{lines[table]:>10} bytes as text{result.size(table):>10} as blocks", flush=True)


def run(case, runner, module, planner, work):
    bars, options, told, is_the_case = CASES[case]
    chart, inventory = work / "chart.csv", work / "inventory.json"
    write_chart(chart, bars)
    options = ["--so", module, "--ohlcv", chart, "--input-tf", 1, "--script-tf", 1, "--run-id", 'a "run"', *options]
    if case == "window":
        inventory.write_text(json.dumps({
            "schema": "pineforge-request-feed-inventory/v1", "source_sha256": "0" * 64,
            "artifact_sha256": hashlib.sha256(module.read_bytes()).hexdigest(),
            "primary_chart_timeframe": "1", "entries": []}), encoding="utf-8")
        options += ["--request-feed-inventory", inventory]
    options = list(map(str, options))
    os.environ.update(told, PINEFORGE_REPLAY_RQ_PLANNER=str(planner))
    programs = {"native": [str(runner)],
                "python": [sys.executable, "-B", str(Path(proof.__file__).resolve()), "--reference"]}

    def both(form, stream):
        """The same run in both programs, which write and print the same bytes."""
        way = f"format_{form}_{'stream' if stream else 'file'}"
        native, python = (launch(program, options, work / f"{name}_{way}", form, stream)
                          for name, program in programs.items())
        same_bytes(f"{way}, the run", native[0], python[0])
        same_bytes(f"{way}, the printed report", native[1], python[1])
        return native

    ways = (False, True)
    texts = [both(1, stream) for stream in ways]
    rows = read_text(texts[0][0])[1]
    print(case, {table: len(kept) for table, kept in rows.items()}, flush=True)
    assert is_the_case(rows), "NOT COMPARED: the run isn't what the case is for"
    for stream, (text, as_text) in zip(ways, texts):
        data, printed = both(2, stream)
        with ResultFile(stream=io.BytesIO(data)) as result:
            compare(result, printed, text, as_text)
            if case == "many_rows":
                blocks = {table: sum(1 for _ in result.columns(table)) for table in result.tables}
                assert all(blocks[table] > 1 for table in blocks if table != "constant"), blocks
            show_sizes(result, data, printed, text)


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
