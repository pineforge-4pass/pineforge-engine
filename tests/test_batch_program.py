# SPDX-License-Identifier: Apache-2.0
"""Run the strategy driver and the batch program with built strategy libraries."""
import csv
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys
import threading

import pytest

from test_batch_aux_security import HEADER, MINUTE, SCRIPTS, START, bar, invoke
from test_batch_own_feeds import CHART, DAILY, csv_text, output_rows


@pytest.fixture
def runner(monkeypatch, tmp_path):
    for name in tuple(os.environ):
        if name.startswith(("PINEFORGE_", "PF_")):
            monkeypatch.delenv(name)
    monkeypatch.setenv("TMPDIR", str(tmp_path))
    return os.environ["TEST_PINEFORGE_RUN"]


def bars(path, minutes, prices):
    path.write_text(HEADER + "".join(bar(START + i * minutes * MINUTE, p)
                                     for i, p in enumerate(prices)))
    return path


def command(runner, module, chart, frame, script=None):
    return [runner, "--so", os.environ[module], "--ohlcv", chart, "--spill-dir", chart.parent,
            "--input-tf", frame, "--script-tf", script or frame]


def test_default_program_writes_ctypes_files(runner, tmp_path, monkeypatch):
    chart = bars(tmp_path / "chart.csv", 5, range(100, 106))
    aux = bars(tmp_path / "aux.csv", 1, [7] * 30)
    (tmp_path / "inputs.json").write_text(json.dumps({
        "input_tf": "5", "script_tf": "5", "aux_security_ohlcv_csv": str(aux),
        "aux_security_input_tf": "1"}))
    monkeypatch.setenv("PINEFORGE_STRATEGY_PROGRAM", runner)
    args = [sys.executable, "-B", SCRIPTS / "run_strategy.py", tmp_path, "--so-name",
            os.environ["TEST_AUX_SO"], "--ohlcv", chart, "--no-trim-output"]
    old, new = tmp_path / "ctypes", tmp_path / "automatic"
    invoke([*args, "--runner", "ctypes", "-o", old / "trades.csv"], 0)
    result = subprocess.run([*args, "-o", new / "trades.csv"], capture_output=True, text=True)
    assert result.returncode == 0, (
        f"NOT COMPARED: expected exit 0, got {result.returncode}: {result.stdout} {result.stderr}")
    choices = [s for s in result.stderr.splitlines() if s.startswith("engine.runner:")]
    assert choices == [f"engine.runner: program ({runner})"], (
        f"NOT COMPARED: expected program {runner}, got {choices}: {result.stderr}")
    # The program alone writes this record, after publishing the report.
    receipt = new / "trades.csv.memory.json"
    assert receipt.is_file(), f"NOT COMPARED: expected a program record at {receipt}, got none"
    record = json.loads(receipt.read_text())
    assert (record["chart_bars"], record["trades"], record["code"]) == (6, 1, None), record

    # One trade: two sides, one percentage row, one set of figures.
    for name, lines in (("trades.csv", 3), ("trades_full.csv", 3), ("trades_tv_digits.csv", 3),
                        ("trades_tv_percent.csv", 2), ("trades_tv_figures.json", 1)):
        files = [p.read_bytes() if p.is_file() else b"" for p in (old / name, new / name)]
        counts = [data.count(b"\n") for data in files]
        assert counts == [lines, lines], (
            f"NOT COMPARED: {name} expected {lines} lines, got ctypes/program {counts}")
        assert files[1] == files[0], name
    with (old / "trades.csv").open(newline="") as stream:
        sizes = [float(row["Qty"]) for row in csv.DictReader(stream)]
    assert sizes == [7, 7]  # The order size is the one-minute close.


def refused(args, message, code="run_request_invalid", reason=None, status=1):
    failure = json.loads(invoke(args, status))
    assert failure["code"] == code and message in failure["error"], failure
    if reason is not None:
        assert failure["args"]["reason"] == reason, failure


def unsupported(args, name):
    absent = [args[0], "--so", os.environ["TEST_NO_FEEDS_SO"], *args[3:]]
    refused(absent, f"{name}: not supported by this strategy",
            "strategy_library_incompatible", "setter_missing")


def test_program_capabilities(runner):
    def capabilities(module):
        args = [runner, "--so", os.environ[module], "--capabilities-json"]
        return json.loads(invoke(args, 0))["capabilities"]

    assert set(capabilities("TEST_FEEDS_SO")["options"]) == {
        "--aux-security-finer-feed", "--magnifier-chart", "--trade-totals", "extras", "recorded"}
    assert "options" not in capabilities("TEST_NO_FEEDS_SO")


def test_program_finds_a_library_in_the_current_folder(runner):
    module = Path(os.environ["TEST_FEEDS_SO"])
    result = subprocess.run([runner, "--so", module.name, "--capabilities-json"], cwd=module.parent,
                            capture_output=True, text=True)
    assert result.returncode == 0, result.stdout + result.stderr


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def chart_record(path):
    values = hashlib.sha256(b"pineforge:ohlcv:barc-le:v1\0")
    with path.open(newline="") as stream:
        for stamp, *prices in list(csv.reader(stream))[1:]:
            values.update(struct.pack("<5dq", *map(float, prices), int(stamp)))
    return {"source_file_sha256": digest(path), "source_values_sha256": values.hexdigest()}


def test_program_finer_feed(runner, tmp_path):
    chart = bars(tmp_path / "chart.csv", 10, range(100, 106))
    first = bars(tmp_path / "first.csv", 5, [7] * 12)
    finer = bars(tmp_path / "finer.csv", 1, range(1, 61))
    base = command(runner, "TEST_AUX_SO", chart, "10")
    args = [*base, "--aux-security-feed", first, "--aux-security-input-tf", "5"]
    feed, frame = "--aux-security-finer-feed", "--aux-security-finer-input-tf"
    pair = [feed, finer, frame, "1"]
    report = json.loads(invoke(args + pair, 0))
    # The one-minute request sizes the order at the end of the second ten-minute bar.
    assert [t["qty"] for t in report["trades"]] == [20]
    assert report["applied_runtime"]["aux_security_finer_feed"] == {
        "input_tf": "1", **chart_record(finer)}

    for incomplete in ([feed, finer], [frame, "1"], [feed], [feed, finer, frame, ""]):
        refused(args + incomplete, f"{feed} and {frame} must be set together", status=2)
    refused(base + pair, f"{feed} needs --aux-security-feed: "
            "the second auxiliary feed is read only beside the first", status=2)
    unsupported(args + pair, feed)
    for tf, reason, detail in (
            ("bad", "timeframe", "requires a fixed positive input_tf"),
            ("5", "not_finer", "input_tf must be fixed and strictly finer than the first"),
            ("2", "not_divisor", "input_tf must evenly divide the first")):
        refused([*args, feed, finer, frame, tf], "second auxiliary feed " + detail,
                "security_feed_refused", "aux_feed_" + reason)
    finer.write_text(HEADER + bar(START, 1) * 2)
    refused(args + pair, "second auxiliary feed timestamps must be strictly increasing",
            "security_feed_refused", "aux_feed_order")
    finer.write_text(HEADER)
    refused(args + pair, f"{feed}: {finer}: no bars", "security_feed_refused", "aux_feed_shape")
    finer.write_text(HEADER + bar(START, "bad"))
    refused(args + pair, f"{feed}: {finer} line 2: not a number",
            "security_feed_refused", "aux_feed_shape")
    # The chart skips minutes 10 through 19. Only the second feed has a bar in the gap.
    chart.write_text(HEADER + bar(START, 100) + bar(START + 20 * MINUTE, 102))
    first.write_text(HEADER + bar(START, 7) + bar(START + 20 * MINUTE, 7))
    finer.write_text(HEADER + bar(START + 10 * MINUTE, 11))
    refused(args + pair, "second auxiliary feed bar does not map to a chart bar", "engine_invariant")


def test_program_magnifier_chart(runner, tmp_path):
    chart, daily = tmp_path / "minutes.csv", tmp_path / "daily.csv"
    # The first minute starts after the daily open, at a different price.
    chart.write_text(csv_text([(stamp + MINUTE, close, high, low, close, volume)
                               for stamp, _, high, low, close, volume in DAILY[:5]]))
    daily.write_text(csv_text(DAILY[:5]))
    args = command(runner, "TEST_CASH_SO", chart, "1", "1D")
    option = "--magnifier-chart"
    enabled = [*args, "--bar-magnifier", "true", option, daily]
    report = json.loads(invoke(enabled, 0))
    # The orders on days two and four fill at the next daily opens.
    assert [(t["entry_price"], t["exit_price"]) for t in report["trades"]] == [
        (DAILY[2][1], DAILY[4][1])]
    assert report["applied_runtime"]["magnifier_chart"] == chart_record(daily)

    refused([*args, option], f"{option} requires a value", status=2)
    refused([*args, option, daily], f"{option} needs --bar-magnifier true", status=2)
    refused([*enabled, "--report-policy", "selected-window/v1"],
            f"selected-window mode does not take {option}", status=2)
    unsupported(enabled, option)
    daily.write_text(csv_text(DAILY[:1] * 2))
    refused(enabled, "bar[1].timestamp must be strictly increasing",
            "chart_bars_rejected", "not_increasing")
    daily.write_text(HEADER + f"{DAILY[0][0]},10,11,9,12,1\n")
    refused(enabled, "bar[0].high must not be below open or close",
            "chart_bars_rejected", "high_below_body")
    daily.write_text(HEADER)
    refused(enabled, f"{option}: {daily}: no bars", "chart_bars_unreadable", "empty")


def test_program_trade_totals(runner, tmp_path):
    chart = bars(tmp_path / "chart.csv", 1, range(100, 110))
    args = command(runner, "TEST_CASH_SO", chart, "1")
    option, totals = "--trade-totals", tmp_path / "totals"
    totals.write_bytes(b"old" * 16)  # More than two records: the runner must truncate the file.
    report = json.loads(invoke([*args, option, totals], 0))
    # Two units from 102 to 104, then 100 from 107 to 109. One close precedes the second entry.
    assert [t["pnl"] for t in report["trades"]] == [4, 200]
    assert totals.read_bytes() == struct.pack("=dQdQ", 4, 0, 204, 1)
    refused([*args, option, ""], f"{option} requires a value", status=2)
    refused([*args, "--profile", "jailed", option, totals], f"--profile jailed refuses {option} paths")
    refused([*args, option, tmp_path], f"{option}: {tmp_path}:")
    unsupported([*args, option, totals], option)


def indexed_run(runner, folder, document):
    chart, index = folder / "chart.csv", folder / "feeds.json"
    chart.write_text(csv_text(CHART))
    index.write_text(json.dumps(document))
    return [*command(runner, "TEST_FEEDS_SO", chart, "240"), "--symbol-feeds", index]


def test_program_extra_columns(runner, tmp_path):
    from pf_bars import convert_csv

    feed = tmp_path / "other.csv"
    names = ["delta", "weight"]
    # The requested column comes first in the index and last in the file.
    values = [None if i == 1 else i - 3.5 for i in range(len(CHART))]
    header = "timestamp,open,high,low,close,volume,weight,delta"
    feed.write_text(csv_text([(*row, 99, "" if v is None else v)
                              for row, v in zip(CHART, values)], header))
    entry = {"feeds": {"240": feed.name}, "extras": {"240": names}}
    doc = {"symbols": {"SYN:OTHER": entry}}
    args = indexed_run(runner, tmp_path, doc)
    inputs = {"symbol": "SYN:OTHER", "period": "240", "column": "delta"}
    report = json.loads(invoke([*args, "--outputs", "--inputs", json.dumps(inputs)], 0))
    assert [row[3] for row in output_rows(report)] == values
    record = report["applied_runtime"]["symbol_feeds"]["symbols"]["SYN:OTHER"]["feeds"]["240"]
    assert (record["extras"], record["source_file_sha256"]) == (names, digest(feed))

    unsupported(args, "--symbol-feeds: extras")
    label = f"--symbol-feeds: feed SYN:OTHER@240 ({feed})"
    feed.write_text(csv_text([(*CHART[0], 99, "bad")], header))
    refused(args, f"{label} line 2: not a number", "symbol_feeds_refused", "feed_value_not_number")
    feed.write_text(csv_text(CHART))
    refused(args, f"{label}: no column delta, weight", "symbol_feeds_refused", "feed_columns_missing")
    binary = tmp_path / "other.bin"
    convert_csv(feed, binary, symbol="SYN:OTHER", tf="240", feed=True, fresh_private_directory=True)
    entry["feeds"]["240"] = binary.name
    refused(indexed_run(runner, tmp_path, doc), f"({binary}): no column delta, weight",
            "symbol_feeds_refused", "feed_columns_missing")
    entry["extras"] = {"1D": names}
    refused(indexed_run(runner, tmp_path, doc), "SYN:OTHER: extras must be {TF: [COLUMN, ...]}, "
            "each TF one of feeds", "symbol_feeds_refused", "entry_shape")


def test_program_recorded_series(runner, tmp_path):
    series = tmp_path / "values.csv"
    header = "chart_open_ms,value\n"
    series.write_text(header + f"{CHART[1][0]},8.5\n{CHART[2][0]},\n{CHART[4][0]},-3\n")
    entry = {"key": "score", "file": series.name}
    doc = {"symbols": {}, "recorded": [entry]}
    args = indexed_run(runner, tmp_path, doc)
    report = json.loads(invoke([*args, "--outputs", "--inputs", '{"recorded":"score"}'], 0))
    # A blank value and a missing row both leave a gap at that open.
    values = [None] * len(CHART)
    values[1], values[4] = 8.5, -3
    assert [row[3] for row in output_rows(report)] == values
    assert report["applied_runtime"]["recorded_series"] == {
        "score": {"rows": 3, "source_file_sha256": digest(series)}}

    unsupported(args, "--symbol-feeds: recorded")
    label = f"--symbol-feeds: recorded score ({series})"
    series.write_text(header + f"{START},1\n{START},2\n")
    refused(args, "the engine refused the recorded series score: strategy_set_recorded_series: "
            "chart open times must be strictly increasing (row 1)",
            "recorded_request_refused", "times_not_increasing")
    series.write_text(header + f"{START},bad\n")
    refused(args, f"{label} line 2: not a number", "symbol_feeds_refused", "feed_value_not_number")
    series.write_text("timestamp,value\n")
    refused(args, f"{label}: no column chart_open_ms", "symbol_feeds_refused", "feed_columns_missing")
    doc["recorded"] = [entry, entry]
    refused(indexed_run(runner, tmp_path, doc), "recorded: two series for score",
            "symbol_feeds_refused", "index_duplicate_key")
    doc["recorded"] = [dict(entry, file="")]
    refused(indexed_run(runner, tmp_path, doc),
            'recorded must be an array of {"key": STR, "file": CSV}', "symbol_feeds_refused", "entry_shape")


def test_program_finds_every_file_that_came_through_a_pipe(runner, tmp_path, monkeypatch):
    """With --work-file-limit auto the run counts all of its files before it loads the first. It reads each pipe
    once, into a file, and every loader has to find it there, also one that writes the path in another way."""
    monkeypatch.chdir(tmp_path)
    chart, first, finer = (bars(tmp_path / f"{name}.csv", minutes, prices) for name, minutes, prices in (
        ("ten", 10, range(100, 106)), ("first", 5, [7] * 12), ("finer", 1, range(1, 61))))
    minutes, daily, other, series = (tmp_path / f"{name}.csv" for name in ("minutes", "daily", "other", "values"))
    minutes.write_text(csv_text([(stamp + MINUTE, close, high, low, close, volume)
                                 for stamp, _, high, low, close, volume in DAILY[:5]]))
    daily.write_text(csv_text(DAILY[:5]))
    other.write_text(csv_text([(*row, 1) for row in CHART], "timestamp,open,high,low,close,volume,delta"))
    series.write_text(f"chart_open_ms,value\n{CHART[1][0]},8.5\n")
    *indexed, index = indexed_run(runner, tmp_path, {
        "symbols": {"SYN:OTHER": {"feeds": {"240": other.name}, "extras": {"240": ["delta"]}}},
        "recorded": [{"key": "score", "file": series.name}]})
    for files, args in (
            ((chart, first, finer), [*command(runner, "TEST_AUX_SO", chart, "10"), "--aux-security-feed", first,
                                     "--aux-security-input-tf", "5", "--aux-security-finer-feed", finer,
                                     "--aux-security-finer-input-tf", "1"]),
            ((minutes, daily), [*command(runner, "TEST_CASH_SO", minutes, "1", "1D"), "--bar-magnifier", "true",
                                "--magnifier-chart", daily]),
            ((other, series), [*indexed, f"./{index.name}", "--outputs", "--inputs", '{"recorded":"score"}'])):
        said = []
        for pipes in ((), files):
            for file in pipes:  # each under the name of its file
                data = file.read_bytes()
                file.unlink()
                os.mkfifo(file)
                threading.Thread(target=file.write_bytes, args=(data,), daemon=True).start()
            result = subprocess.run([*args, "--work-file-limit", "auto"], capture_output=True, timeout=60)
            assert result.returncode == 0, (pipes, result)
            said.append((re.sub(rb'"elapsed_seconds":[^,}]*', b"", result.stdout), result.stderr))
        assert said[0] == said[1], files
