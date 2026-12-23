# SPDX-License-Identifier: Apache-2.0
"""The batch runner writes the names and comments of its trades to a file of their own."""
import hashlib
import json
from pathlib import Path
import sys
import tempfile

from test_batch_aux_security import HEADER, MINUTE, START, bar
from test_batch_missing_options import refused
from test_batch_missing_values import invoke

BARS = 20


def rows(command, work):
    def report(*options):
        document = invoke([*command, *options], 0)
        document.pop("elapsed_seconds")
        return document

    # Without the option the engine drops the rows of closed trades. The report says the same.
    plain, companion = report(), work / "texts.jsonl"
    assert report("--trade-text", companion, "--run-id", "run 1") == plain

    # docs/design/report-channel.md, "Optional trade text companion", has the form of the file.
    lines = companion.read_bytes().splitlines(keepends=True)
    assert all(line.endswith(b"\n") for line in lines), lines
    header, *trades, trailer = map(json.loads, lines)
    assert header == {
        "schema": "pf-trade-text", "version": 1, "run_id": "run 1",
        "fields": ["run_id", "row_index", "entry_incarnation", "entry_id",
                   "exit_id", "entry_comment", "exit_comment"]}, header
    assert trailer == {
        "trailer": "pf-trade-text", "version": 1, "counts": {"T": len(trades)},
        "sha256": hashlib.sha256(b"".join(lines[:-1])).hexdigest()}, trailer

    # The script buys on the bars 0, 2, 4 and so on. The last lot is open when the run ends.
    assert [trade["open_at_end"] for trade in plain["trades"]] == [False] * 9 + [True], plain["trades"]
    assert [trade[:4] for trade in trades] == [
        ["T", "run 1", index, trade["entry_incarnation"]]
        for index, trade in enumerate(plain["trades"])], trades
    # A blank comment shows the entry's name, as strategy_closed_trade_entry_comment does.
    assert [trade[6] for trade in trades] == ["L"] + [f"in {2 * n}" for n in range(1, 10)], trades
    assert [trade[7] for trade in trades[:9]] == [f'"out" \u00e9 \\ {2 * n + 1}' for n in range(9)], trades

    # The report sink has the other names, also those of the open lot.
    sink = work / "report.sink"
    report("--report-sink", sink)
    head, *records, _ = map(json.loads, sink.read_bytes().splitlines())
    fields, = (record["fields"] for record in head["records"] if record["type"] == "T")
    named = [dict(zip(fields, record[1:])) for record in records if record[0] == "T"]
    assert [[trade[3], trade[4], trade[5], trade[7]] for trade in trades] == [
        [row["entry_incarnation"], row["entry_id"], row["exit_id"], row["exit_comment"]]
        for row in named], (trades, named)


def refusals(command, work):
    chart, finished, companion = work / "chart.csv", work / "finished.jsonl", work / "texts.jsonl"
    finished.write_text("finished\n", encoding="utf-8")
    folder = "error: --trade-text parent directory must exist and be writable"
    for options, message in (
            (["--trade-text", finished], "error: --trade-text requires a new output path"),
            (["--trade-text", companion, "--report-replay-sink", companion],
             "error: --trade-text requires a new output path"),
            (["--trade-text", ""], "error: --trade-text path must not be empty"),
            (["--trade-text"], "error: --trade-text path must not be empty"),
            (["--trade-text", work / "none" / "texts.jsonl"], folder),
            (["--trade-text", chart / "texts.jsonl"], folder),
            (["--trade-text", companion, "--report-sink", work / "report.sink"],
             "error: --trade-text cannot be combined with --report-sink"),
            (["--trade-text", companion, "--process-memory-limit", "auto"],
             "error: the process memory limit cannot be combined with --trade-text"),
            (["--trade-text", companion, "--memory-plan"],
             "error: --memory-plan cannot be combined with --trade-text")):
        record, _ = refused([*command, *options], 2)
        assert record["code"] == "run_request_invalid", record
        assert record["error"].startswith(message), (message, record)
    # A jailed run takes no folder either.
    jailed = [part for part in command if part not in ("--spill-dir", work)]
    record, _ = refused([*jailed, "--profile", "jailed", "--trade-text", companion], 1)
    assert record["error"].startswith("error: --profile jailed refuses --trade-text"), record
    assert not companion.exists()
    assert finished.read_text(encoding="utf-8") == "finished\n"


if __name__ == "__main__":
    case, runner, module = sys.argv[1], *map(Path, sys.argv[2:])
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        folder = Path(directory)
        bars = folder / "chart.csv"
        bars.write_text(HEADER + "".join(bar(START + n * MINUTE, 100 + n) for n in range(BARS)),
                        encoding="utf-8")
        {"rows": rows, "refusals": refusals}[case](
            [runner, "--so", module, "--ohlcv", bars, "--input-tf", "1", "--script-tf", "1",
             "--spill-dir", folder], folder)
