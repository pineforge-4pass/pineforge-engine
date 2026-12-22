"""The runner's feed index through a built, same-instrument request strategy."""
import base64
import contextlib
import hashlib
import io
import json
import os
from pathlib import Path
import struct

import pytest

import pf_bars
import run_json
from run_json_symbol_feeds_test import DAY, H4, bars, csv_text


MONDAY = 1_736_121_600_000  # 2025-01-06 00:00 UTC
# Include the next Monday so the week has a following period.
CHART = bars(MONDAY, H4, 8 * 6)
DAILY = [(MONDAY + i * DAY, 500 + i, 550 - i, 450 - i, 520 + i, 8000 + i)
         for i in range(8)]


def aggregate(rows):
    return (rows[0][1], max(r[2] for r in rows), min(r[3] for r in rows),
            rows[-1][4], sum(r[5] for r in rows))


def chart_request(tmp_path):
    chart = tmp_path / "chart.csv"
    chart.write_text(csv_text(CHART))
    return ["--so", os.environ["PF_OWN_FEEDS_SO"], "--ohlcv", str(chart),
            "--input-tf", "240", "--script-tf", "240"]


def run_request(tmp_path, *, days=None, period="1D", selected=False):
    argv = chart_request(tmp_path) + ["--inputs", json.dumps({"period": period}), "--outputs"]
    doc = {"symbols": {}}
    if days is not None:
        path = tmp_path / "daily.csv"
        path.write_text(csv_text(days))
        if selected:
            binary = tmp_path / "daily.bin"
            pf_bars.convert_csv(path, binary, symbol="chart", tf="1D", feed=True)
            path = binary
        doc["own_feeds"] = {"D": path.name}
    index = tmp_path / "feeds.json"
    index.write_text(json.dumps(doc))
    argv += ["--symbol-feeds", str(index)]
    if selected:
        inventory = tmp_path / "requests.json"
        inventory.write_text(json.dumps({
            "schema": "pineforge-request-feed-inventory/v1",
            "source_sha256": "0" * 64,
            "artifact_sha256": hashlib.sha256(Path(argv[1]).read_bytes()).hexdigest(),
            "primary_chart_timeframe": "240",
            "entries": [{"kind": "input", "key": "period", "default": "1D"}],
        }))
        argv += ["--report-policy", "selected-window/v1", "--preroll-bars", "0",
                 "--window-start-ms", str(MONDAY), "--fed-start-ms", str(MONDAY),
                 "--window-end-ms", str(CHART[-1][0] + H4),
                 "--request-feed-inventory", str(inventory)]
    with contextlib.redirect_stdout(io.StringIO()) as output:
        status = run_json.main(argv)
    assert status == 0, output.getvalue()
    report = json.loads(output.getvalue())
    return output_rows(report), report


def output_rows(report):
    recorded = report["outputs"]
    opens = recorded["bars"]["open_ms"]
    expected = [r[0] for r in CHART]
    assert opens == expected, f"NOT COMPARED: expected chart opens {expected}, got {opens}"
    columns = [s["values"] for s in recorded["series"]]
    lengths = [len(col) for col in columns]
    assert lengths == [len(CHART)] * 5, (
        f"NOT COMPARED: expected five columns of {len(CHART)} bars, got {lengths}")
    return list(zip(*columns))


def test_own_daily_values(tmp_path):
    rows, _ = run_request(tmp_path, days=DAILY)
    assert rows[5::6] == [day[1:] for day in DAILY]


def test_no_own_feed_aggregates_the_chart(tmp_path):
    supplied, _ = run_request(tmp_path, days=DAILY)
    rows, report = run_request(tmp_path)
    assert rows[5::6] == [aggregate(CHART[i:i + 6]) for i in range(0, len(CHART), 6)]
    assert "own_feeds" not in report["applied_runtime"]
    assert rows[5::6] != supplied[5::6]


def test_week_from_own_days(tmp_path):
    rows, _ = run_request(tmp_path, days=DAILY, period="1W")
    assert [row for row in rows if row[0] is not None] == [aggregate(DAILY[:7])]


def test_missing_last_day_keeps_its_chart_aggregate(tmp_path):
    rows, _ = run_request(tmp_path, days=DAILY[:-1])
    assert rows[5::6] == [day[1:] for day in DAILY[:-1]] + [aggregate(CHART[-6:])]


def daily_record():
    digest = hashlib.sha256(b"pineforge:symbol-feed:barc-close-le:v1\0")
    for stamp, *values in DAILY:
        digest.update(struct.pack("<5dqq", *values, stamp, stamp + DAY))
    return {"1D": {"bars": len(DAILY), "first_ts": DAILY[0][0], "last_ts": DAILY[-1][0],
                   "source_values_sha256": digest.hexdigest()}}


def test_selected_window_installs_binary_days_and_fingerprints_them(tmp_path, monkeypatch):
    monkeypatch.setattr(run_json, "trusted_planner_path", lambda: os.environ["PF_OWN_FEEDS_PLAN"])
    rows, report = run_request(tmp_path, days=DAILY, selected=True)
    assert rows[5::6] == [day[1:] for day in DAILY]
    runtime = report["applied_runtime"]
    assert runtime["own_feeds"] == daily_record()
    assert "symbol_feeds" not in runtime
    fingerprint = report["fingerprint"]
    assert fingerprint["provenance"]["runtime"] == runtime
    assert json.loads(base64.b64decode(fingerprint["token"]))["runtime"] == runtime


@pytest.mark.parametrize("feeds,reason,detail", [
    ({"D": "absent.csv"}, "feed_unreadable", "absent.csv"),
    ({"D": "daily.csv", "1D": "daily.csv"}, "duplicate_timeframe", "1D"),
    ({"D": "daily.csv"}, "library_without_symbol_feeds", "strategy_set_native_security_feed"),
    ({"D": "daily.csv"}, "too_many_feeds", "more than 1 feeds"),
    (None, "feeds_not_object", "object"),
], ids=["unreadable", "alias", "no-export", "combined-limit", "not-object"])
def test_own_feed_failure_line(tmp_path, feeds, reason, detail):
    argv = chart_request(tmp_path)
    (tmp_path / "daily.csv").write_text(csv_text(DAILY))
    doc = {"symbols": {}, "own_feeds": feeds}
    if reason == "library_without_symbol_feeds":
        argv[1] = os.environ["PF_NO_OWN_FEEDS_SO"]
    if reason == "too_many_feeds":
        doc["symbols"]["other"] = {"feeds": {"1D": "daily.csv"}}
        argv += ["--max-symbol-feeds", "1"]
    index = tmp_path / "feeds.json"
    index.write_text(json.dumps(doc))
    with contextlib.redirect_stdout(io.StringIO()) as output:
        status = run_json.main(argv + ["--symbol-feeds", str(index)])
    text = output.getvalue()
    assert status == 1, text
    assert text.endswith("\n") and text.count("\n") == 1
    line = json.loads(text)
    assert (line["code"], line["args"]) == ("symbol_feeds_refused", {"reason": reason})
    assert detail in line["error"]


def test_without_own_feeds_output_bytes(tmp_path, monkeypatch):
    """Use the OFF clock and raw channels. The two-tree box also supplies main."""
    runner = Path(run_json.__file__).resolve()
    monkeypatch.syspath_prepend(str(runner.parents[1] / "tests" / "report_channel"))
    from test_off_identity import invoke

    args = chart_request(tmp_path)
    (tmp_path / "other.csv").write_text(csv_text(DAILY))
    index = tmp_path / "feeds.json"
    indexed = args + ["--symbol-feeds", str(index)]
    environment = {k: v for k, v in os.environ.items() if not k.startswith("PINEFORGE_")}
    other = {"other": {"feeds": {"D": "other.csv"}}}
    cases = [
        ("plain", args, {}, 0),
        ("unknown", indexed, {"symbols": {}, "unrelated": True}, 0),
        ("other", indexed, {"symbols": other}, 0),
        ("failure", indexed, {"symbols": {"other": {"feeds": {"D": "absent.csv"}}}}, 1),
    ]
    for route in ("full", "path-sink", "fd-sink"):
        results = {}
        for name, request, doc, status in cases:
            index.write_text(json.dumps(doc))
            work = tmp_path / route / name
            result = invoke(runner, request, route, work / "tree", environment)
            assert result.exit_status == status, result.detail()
            line = json.loads(result.stdout)
            if status:
                assert line["args"] == {"reason": "feed_unreadable"}
            else:
                assert "own_feeds" not in line["applied_runtime"]
                assert line["fingerprint"]["digest"]
                if route != "full":
                    assert result.sink
            results[name] = result.stdout, result.stderr, result.sink
            if "PF_OWN_FEEDS_BASE" in environment:
                base = Path(environment["PF_OWN_FEEDS_BASE"]).resolve()
                assert base.is_file() and not base.samefile(runner), (
                    f"NOT COMPARED: expected a separate main runner; base={base}, tree={runner}")
                reference = invoke(base, request, route, work / "base", environment)
                assert result == reference, (route, name, reference.detail(), result.detail())
        assert results["plain"] == results["unknown"]
        index.write_text(json.dumps({"symbols": {}, "own_feeds": {"D": "other.csv"}}))
        supplied = invoke(runner, indexed, route, tmp_path / route / "own", environment)
        assert supplied.exit_status == 0, supplied.detail()
        assert supplied.stdout != results["plain"][0]
