"""Preflight discovery for the named-sink summary contract tests."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests"))

from test_run_json_sink_summary import *  # noqa: F401,F403,E402


def test_paid_open_entry_summary():
    from types import SimpleNamespace

    report = run_json.ReportC()
    rows = (run_json.TradeC * 2)()
    rows[0].pnl, rows[0].commission = 6.0, 2.0
    rows[1].pnl, rows[1].commission, rows[1].open_at_end = 2.0, 2.0, 1
    rows[1].entry_commission = 1.0
    report.trades, report.trades_len, report.total_trades = rows, 2, 2
    report.net_profit = 5.0
    report.metrics.all.num_trades = 1
    array = run_json.build_report_dict(report, Path("case.csv"), 2, 0, 60000, 0, {}, {})
    summary = run_json.ReportSinkSummaryC(count_t=2, wins=1, complete=1)
    summary.open_count = 1
    sink = SimpleNamespace(fd_mode=True, counts={"T": 2}, summary=summary)
    for result in (array["summary"], run_json._sink_summary(report, sink)):
        assert result["total_trades"] == result["wins"] == 1
        assert result["losses"] == 0 and result["win_rate_pct"] == 100
        assert result["net_pnl"] == result["avg_trade"] == 5
