"""Preflight discovery for the named-sink summary contract tests."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests"))

from test_run_json_sink_summary import *  # noqa: F401,F403,E402


@pytest.mark.parametrize("counted", [1, 2])  # by the engine's totals: a native run can have the open one count, too
def test_paid_open_entry_summary(counted):
    from types import SimpleNamespace

    report = run_json.ReportC()
    rows = (run_json.TradeC * 2)()
    rows[0].pnl, rows[0].commission = 6.0, 2.0
    rows[1].pnl, rows[1].commission, rows[1].open_at_end = 2.0, 2.0, 1
    rows[1].entry_commission = 1.0
    report.trades, report.trades_len, report.total_trades = rows, 2, 2
    report.net_profit = 5.0
    report.metrics.all.num_trades = counted
    array = run_json.build_report_dict(report, Path("case.csv"), 2, 0, 60000, 0, {}, {})
    summary = run_json.ReportSinkSummaryC(count_t=2, wins=counted, complete=1)
    summary.open_count = 1
    sink = SimpleNamespace(fd_mode=True, counts={"T": 2}, summary=summary)
    for result in (array["summary"], run_json._sink_summary(report, sink)):
        assert result["total_trades"] == result["wins"] == counted
        assert result["losses"] == 0 and result["win_rate_pct"] == 100
        assert result["net_pnl"] == 5 and result["avg_trade"] == 5 / counted


@pytest.mark.parametrize("route", ["array", "sink", "fd"])
@pytest.mark.parametrize("pnls, best, worst, drawdown", [
    ((-4.0, -12.0), -4.0, -4.0, -16.0),
    ((3.0, 15.0), 3.0, 3.0, 0.0),
    # expectation corrected: 0.0 -> null, because docs/pages/report-schema.md
    # says "null when no trade has closed" and the only trade here is open.
    ((-8.0,), None, None, -8.0),
])
def test_closed_trade_extrema(tmp_path, route, pnls, best, worst, drawdown):
    import test_run_json_sink_fd as fd
    from test_run_json_selected_sink import NamedSinkLibrary

    # The selected fixture leaves the last position open.
    plan = fd.selected.full_plan()
    if route == "fd":
        library = fd.SelectedFdLibrary(plan, pnls=pnls)
        with fd.Stream() as stream:
            status, text, errors = fd.selected_invoke(
                tmp_path, library, ["--report-sink-fd", str(stream.writer)], no_files=True)
    else:
        library = NamedSinkLibrary(plan, pnls=pnls)
        extra = []
        if route == "array":
            full.without_report_sink(library)
        else:
            extra = ["--report-sink", str(tmp_path / "case.sink")]
        status, text, errors = fd.selected_invoke(tmp_path, library, extra)

    assert (status, errors) == (0, ""), text
    summary = json.loads(text)["summary"]
    assert summary["total_trades"] == len(pnls) - 1
    assert (summary["best_trade"], summary["worst_trade"]) == (best, worst)
    assert summary["max_drawdown"] == drawdown
