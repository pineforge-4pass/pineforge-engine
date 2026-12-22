"""Exercise the auxiliary request feed across the host and image boundary."""

import contextlib
import io
import json
import os
from pathlib import Path
import subprocess
import sys
from unittest import mock

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "scripts"), str(ROOT / "docker")]
import pf_release_run
import run_json
import run_strategy
from run_json_symbol_feeds_test import ST, fake_lib, harness
from test_entrypoint_build_only import Box
from test_pf_release_run import _Docker


HEADER = "timestamp,open,high,low,close,volume\n"
FEED = "PINEFORGE_AUX_SECURITY_FEED"
TF = "PINEFORGE_AUX_SECURITY_INPUT_TF"
SETTER = "strategy_set_aux_security_feed"
LENDER = "strategy_set_aux_security_feed_borrowed_v1"


@pytest.fixture
def feeds(tmp_path, monkeypatch):
    monkeypatch.setenv("PINEFORGE_RUN_JSON_PROFILE", "unjailed")
    monkeypatch.delenv("PINEFORGE_REPORT_SINK", raising=False)
    monkeypatch.delenv(run_strategy.REQUESTS_ROOT_ENV, raising=False)
    chart = tmp_path / "chart.csv"
    chart.write_text(HEADER + "3600000,4,5,3,4,10\n7200000,5,7,4,6,10\n"
                     "10800000,7,9,4,7,10\n14400000,8,9,7,8,10\n")
    aux = tmp_path / "aux bars.csv"
    aux.write_text(HEADER + "3600000,10,12,9,11,3\n5400000,11,13,10,12,4\n"
                   "7200000,12,14,11,13,5\n9000000,13,15,12,14,6\n"
                   "10800000,14,16,13,15,7\n12600000,15,17,14,16,8\n"
                   "14400000,16,18,15,17,9\n16200000,17,19,16,18,10\n",
                   encoding="utf-8-sig")
    return chart, aux


@pytest.mark.parametrize("end", ["unbounded", "inclusive", "exclusive"])
def test_docker_aux_staging(tmp_path, feeds, monkeypatch, end):
    chart, aux = feeds
    (tmp_path / "generated.cpp").write_text("// strategy\n")
    inputs = tmp_path / "inputs.json"
    params = {"aux_security_ohlcv_csv": aux.name, "aux_security_input_tf": "30",
              "input_tf": "60", "script_tf": "60", "ohlcv_start_ms": 7200000}
    argv = ["run_strategy.py", str(tmp_path), "--runner", "docker", "--ohlcv", str(chart)]
    if end == "unbounded":
        argv.append("--no-trim-output")
    else:
        span = {"from": 7200000, "to": 10800000}
        params.update(tv_trades_csv_tz="utc", tv_served_range_ms=span)
        (tmp_path / "tv_trades.csv").write_text(
            "Trade number,Type,Date and time,Signal,Price\n"
            "1,Entry long,1970-01-01 02:00,,5\n")
        provenance = {"rangeMode": "trimmed-chart-window", "requestedRange": span,
                      "returnedRange": span}
        if end == "exclusive":
            provenance["openTradeNumbers"] = []
        (tmp_path / "metrics.json").write_text(json.dumps({"rangeProvenance": provenance}))
    inputs.write_text(json.dumps(params))
    monkeypatch.setattr(sys, "argv", argv)
    image = _Docker("10001:10001")
    with mock.patch.object(pf_release_run.subprocess, "run", side_effect=image.run):
        assert run_strategy.main() == 0
    assert f"{FEED}=/in/aux_security.csv" in image.launch
    assert f"{TF}=30" in image.launch
    data = image.staged()["in/aux_security.csv"][3]
    if end == "unbounded":
        assert data == aux.read_bytes()
        del params["aux_security_input_tf"]
        inputs.write_text(json.dumps(params))
        with mock.patch.object(pf_release_run.subprocess, "run") as launch:
            with pytest.raises(ValueError, match="must be set together"):
                run_strategy.main()
            with pytest.raises(pf_release_run.ReleaseRunError, match="must be set together"):
                pf_release_run.run_release(tmp_path / "generated.cpp", chart,
                                           aux_security_ohlcv_csv=aux)
            launch.assert_not_called()
    else:
        # Keep history before chart start and the whole last included chart bar.
        staged = tmp_path / "staged.csv"
        staged.write_bytes(data)
        before = 14400000 if end == "inclusive" else 10800000
        expected, n, *_ = run_strategy._load_aux_bars_snapshot(aux, before_ms=before)
        installed, count, _ = run_json.load_bars(staged)
        assert count == n > 0, f"NOT COMPARED: staged={count} ctypes={n} bars"
        assert bytes(installed) == bytes(expected)


@pytest.mark.parametrize("missing", [None, TF, FEED])
def test_entrypoint_aux_pair(tmp_path, missing):
    box = Box(tmp_path)
    env = {FEED: str(box.indir / "aux bars.csv"), TF: "30"}
    Path(env[FEED]).write_text(HEADER + "1800000,10,12,9,11,3\n")
    if missing:
        del env[missing]
    result = box.run({**box.cpp_input(), **env}, build=True)
    if missing:
        assert result.returncode == 2, result.stderr
        assert FEED in result.stderr.decode() and TF in result.stderr.decode()
        assert not (box.work / "engine-step.json").exists()
    else:
        assert result.returncode == 0, result.stderr
        argv = box.manifest()["argv"]
        i = argv.index("--aux-security-feed")
        assert argv[i:i + 4] == ["--aux-security-feed", env[FEED],
                                 "--aux-security-input-tf", env[TF]]


def test_run_json_aux_feed(feeds, harness):
    _, aux = feeds
    expected, count, values_sha, file_sha, _ = run_strategy._load_aux_bars_snapshot(aux)
    flags = ["--aux-security-feed", str(aux), "--aux-security-input-tf", "30"]
    # An older library copies the bars. A newer one reads them where the program holds them.
    for setters in ((SETTER,), (SETTER, LENDER)):
        lib = fake_lib(setters, dict.fromkeys(setters, 0))
        status, text = harness(lib, *flags, "--bench", "--warmup", "1", "--repeats", "1")
        assert status == 0, text
        record = json.loads(text)["applied_runtime"]["aux_security_feed"]
        # The same fields as the runtime block in runner/batch_report.cpp, and no local path.
        assert record == {"input_tf": "30", "source_file_sha256": file_sha,
                          "source_values_sha256": values_sha}
        calls = [c for c in lib.calls if c[0] in (*setters, "run_backtest_full")]
        assert [c[0] for c in calls] == [setters[-1], "run_backtest_full"] * 3
        for _, state, bars, n, tf in calls[::2]:
            assert (state, n, tf) == (ST, count, b"30")
            assert bytes(bars) == bytes(expected)

    for partial in (flags[:2], flags[2:]):
        lib = fake_lib()
        status, text = harness(lib, *partial)
        assert status == 2 and "must be set together" in json.loads(text)["error"]
        assert not lib.calls
    for lib, reason in (
        (fake_lib(), "lacks auxiliary"),
        (fake_lib((SETTER, "strategy_get_last_error"),
                  {SETTER: -1, "strategy_get_last_error": b"invalid feed"}), "invalid feed"),
    ):
        status, text = harness(lib, *flags)
        assert status == 1 and reason in json.loads(text)["error"]
        assert not any(c[0] == "run_backtest_full" for c in lib.calls)
    aux.write_text(HEADER)
    status, text = harness(fake_lib((SETTER,), {SETTER: 0}), *flags)
    assert status == 1 and "no bars" in json.loads(text)["error"]


def test_aux_engine_trades(tmp_path, feeds):
    chart, aux = feeds
    library = Path(os.environ["PINEFORGE_ENTRY_EXPLICIT_LIBRARY"])
    direct = run_strategy.Strategy(library).run(
        chart, input_tf="60", script_tf="60",
        aux_security_ohlcv_csv=aux, aux_security_input_tf="30")
    output = io.StringIO()
    with contextlib.redirect_stdout(output):
        status = run_json.main([
            "--so", str(library), "--ohlcv", str(chart), "--input-tf", "60", "--script-tf", "60",
            "--aux-security-feed", str(aux), "--aux-security-input-tf", "30"])
    assert status == 0, output.getvalue()
    report = json.loads(output.getvalue())
    feed = report["applied_runtime"]["aux_security_feed"]
    assert feed["source_values_sha256"] == direct["aux_security_source_feed_sha256"]
    trades = pf_release_run.report_trades_to_runstrategy_shape(report)
    assert len(direct["trades"]) == len(trades) > 0, (
        f'NOT COMPARED: ctypes={len(direct["trades"])} run_json={len(trades)} trades')
    paths = []
    for route, rows in (("ctypes", direct["trades"]), ("run_json", trades)):
        path = tmp_path / route / "engine_trades.csv"
        path.parent.mkdir()
        run_strategy.write_engine_trades_csv(rows, path)
        paths.append(path)
    assert paths[0].read_bytes() == paths[1].read_bytes()


def test_aux_engine_long_feed(feeds):
    """14.4 MB of finer bars, and 8 MB for all files of the run: none of the bars may lie in one."""
    chart, aux = feeds

    def trades(*limit):
        run = subprocess.run(
            [sys.executable, "-B", str(ROOT / "docker" / "run_json.py"),
             "--so", os.environ["PINEFORGE_ENTRY_EXPLICIT_LIBRARY"], "--ohlcv", str(chart),
             "--input-tf", "60", "--script-tf", "60", "--aux-security-feed", str(aux),
             "--aux-security-input-tf", "30", *limit], capture_output=True, text=True)
        assert run.returncode == 0, run.stdout + run.stderr
        return json.loads(run.stdout)["trades"]

    expected = trades()
    # Every one of these bars lies behind the chart.
    with aux.open("a", encoding="utf-8") as rows:
        rows.writelines(f"{18_000_000 + i * 1_800_000},17,19,16,18,10\n" for i in range(300_000))
    assert expected, "NOT COMPARED: no trade"
    assert trades("--work-file-limit", "8000000") == expected
