# SPDX-License-Identifier: Apache-2.0
"""A calculated value too large for a double is null in the report; the run goes on."""
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

from test_batch_aux_security import HEADER, MINUTE, START, bar

RUN_JSON = Path(__file__).resolve().parents[1] / "docker" / "run_json.py"
HUGE_FEE = json.dumps({"commission_value": 1e308})


def load(data):
    def refuse(token):
        raise AssertionError(f"not a JSON number: {token}")
    return json.loads(data, parse_constant=refuse)


def invoke(command, expected, pass_fds=(), **env):
    result = subprocess.run(command, capture_output=True, pass_fds=pass_fds,
                            env=dict(os.environ, **env))
    if result.returncode != expected:
        raise AssertionError(f"NOT COMPARED: expected exit {expected}, got {result.returncode}: "
                             f"{result.stdout!r} {result.stderr!r}")
    return load(result.stdout)


def check_report(report):
    # Fee and profit follow from the made-up bars: two fees of 1e308 exceed a double.
    trade, = report["trades"]
    assert (trade["qty"], trade["entry_price"], trade["exit_price"]) == (2, 102, 104), trade
    assert trade["entry_commission"] == 1e308, trade
    assert trade["commission"] is None and trade["pnl"] is None, trade
    curve = report["equity_curve"]
    assert curve[0]["equity"] == 1000000 and curve[-1]["equity"] is None, curve
    check_summary(report)


def check_summary(report):
    # The profit, 4 less two fees of 1e308, is a loss although its value is missing.
    summary = report["summary"]
    assert (summary["total_trades"], summary["wins"], summary["losses"]) == (1, 0, 1), summary
    assert report["metrics"]["all"]["num_even"] == 0, report["metrics"]
    for key in ("net_pnl", "avg_trade", "best_trade", "worst_trade", "max_drawdown"):
        assert summary[key] is None, summary


def damage(case, path):
    """Cut the trailer of a finished sink, or remove one value and seal the file again."""
    lines = path.read_bytes().splitlines(keepends=True)
    trailer = json.loads(lines.pop())
    if case != "cut":
        tag, column = {"units": ("T", "qty"), "replay_sum": ("S", "net_profit_sum")}[case]
        fields, = (r["fields"] for r in json.loads(lines[0])["records"] if r["type"] == tag)
        at, = (i for i in range(1, len(lines)) if json.loads(lines[i])[0] == tag)
        row = json.loads(lines[at])
        row[1 + fields.index(column)] = None
        lines[at] = json.dumps(row).encode() + b"\n"
        trailer["sha256"] = hashlib.sha256(b"".join(lines)).hexdigest()
        lines.append(json.dumps(trailer).encode() + b"\n")
    path.write_bytes(b"".join(lines))


def entrypoint(runner, module, chart, work):
    from test_compile_inventory_pipeline import Box, RUNNER_LOG, put_cpp, run_entrypoint

    # The compiler stub emits a placeholder. Run the built module in its place.
    box = Box(work / "box", runner_script=RUNNER_LOG + """
runner = os.environ["TEST_PINEFORGE_RUN"]
argv[argv.index("--so") + 1] = os.environ["TEST_STRATEGY_SO"]
os.execv(runner, [runner, *argv])
""")
    put_cpp(box)
    (box.indir / "ohlcv.csv").write_bytes(chart.read_bytes())
    result = run_entrypoint(box, {
        "TEST_PINEFORGE_RUN": str(runner), "TEST_STRATEGY_SO": str(module),
        "PINEFORGE_INPUT_TF": "1", "PINEFORGE_SCRIPT_TF": "1", "PINEFORGE_OVERRIDES": HUGE_FEE,
    })
    assert result.returncode == 0, (result.returncode, result.stdout, result.stderr)
    check_report(load(result.stdout))


def check_descriptor(command):
    """A report sink descriptor gives no row back to the program; the summary stays the same."""
    rows = invoke(command, 0)
    # Each unit pays 1e306 when it is bought and when it is sold. 2 units earn 4 and
    # pay 4e306; 100 units earn 200 and pay 2e308, too large for a double.
    assert [trade["pnl"] for trade in rows["trades"]] == [-4e306, None], rows["trades"]
    # docs/pages/report-schema.md: a sum that meets such a value is null as well.
    assert rows["summary"]["best_trade"] is None, rows["summary"]
    # The pipe holds the few rows unread. Its number is taken above the reserved 5.
    reader, writer = os.pipe()
    sink = fcntl.fcntl(writer, fcntl.F_DUPFD, 10)
    streamed = invoke([*command, "--report-sink-fd", str(sink)], 0, pass_fds=(sink,))
    for end in (reader, writer, sink):
        os.close(end)
    assert streamed["summary"] == rows["summary"], (streamed["summary"], rows["summary"])


def run(case, runner, module, work):
    chart = work / "chart.csv"
    bars = 10 if case == "descriptor" else 6
    chart.write_text(HEADER + "".join(bar(START + i * MINUTE, 100 + i) for i in range(bars)),
                     encoding="utf-8")
    if case == "entrypoint":
        return entrypoint(runner, module, chart, work)
    options = ["--so", module, "--ohlcv", chart, "--input-tf", "1", "--script-tf", "1",
               "--spill-dir", work]
    if case == "descriptor":
        fee = json.dumps({"commission_type": "cash_per_contract", "commission_value": 1e306})
        for host in ([runner], [sys.executable, "-B", RUN_JSON]):
            check_descriptor([*host, *options, "--overrides", fee])
        return

    refusals = {"units": "the report result trades.qty is not finite",
                "cut": "EOF before trailer",
                "replay_sum": "replay scalar mismatch: net_profit_sum"}
    if case in refusals:
        sink, companion = work / "report.sink", work / "replay.sink"
        target = companion if case == "replay_sum" else sink
        failure = invoke([runner, *options, "--report-sink", sink, "--report-replay",
                          "--report-replay-sink", companion], 1,
                         TEST_AFTER_REPORT=shlex.join([sys.executable, "-B", __file__,
                                                       "damage", case, str(target)]))
        assert refusals[case] in failure["error"], failure
        if case == "units":
            assert failure["code"] == "report_result_invalid", failure
            assert failure["args"] == {"field": "trades.qty", "reason": "nonfinite"}, failure
        return

    options += ["--overrides", HUGE_FEE]
    options += {"report": [], "replay": ["--report-replay"], "metrics": ["--metrics-only=legacy"]}[case]
    program, script = (invoke([*host, *options], 0)
                       for host in ([runner], [sys.executable, "-B", RUN_JSON]))
    for key in ("summary", "trades", "metrics", "equity_curve", "replay"):
        assert program.get(key) == script.get(key), (key, program.get(key), script.get(key))
    if case == "metrics":
        check_summary(program)
    else:
        check_report(program)
    if case == "replay":
        assert program["replay"]["net_profit_sum"] is None, program["replay"]


if __name__ == "__main__":
    if sys.argv[1] == "damage":
        damage(sys.argv[2], Path(sys.argv[3]))
    else:
        with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
            run(sys.argv[1], *map(Path, sys.argv[2:]), Path(directory))
