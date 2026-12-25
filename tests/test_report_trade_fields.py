# SPDX-License-Identifier: Apache-2.0
"""A closed trade has the same fields and values in the report of a backtest and in that of a live run."""
import json
from pathlib import Path
import sys
import tempfile

from native_live_chart_input_e2e import checked, config_args
from native_live_report_e2e import write_csv
from test_batch_missing_values import invoke

# The strategy asks for two units on bar 1 and closes them on bar 3. Each order fills at the next bar's open
# and costs 3.
START, STEP, FEE = 1704067200000, 15 * 60_000, 3
BARS = [dict(ts_open=START + index * STEP, o=100 + index, h=102 + index, l=99 + index, c=101 + index, v=1)
        for index in range(6)]
# The backtest numbers its rows and their entries and writes the side as a word, the live run as a number.
# A field that is new in one report alone belongs in the other one, too, or into this list with its reason.
BACKTEST_ALONE, LIVE_ALONE = {"n", "entry_incarnation", "side"}, {"is_long"}


def main(backtest, live, library):
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        work = Path(directory)
        chart, warmup, feed, ledger = (work / name for name in ("chart.csv", "warmup.csv", "feed.jsonl", "ledger"))
        write_csv(chart, BARS)
        write_csv(warmup, BARS[:2])
        feed.write_text("".join(json.dumps(dict(type="bar", bar=bar)) + "\n" for bar in BARS[2:]))
        one, = invoke([backtest, "--so", library, "--ohlcv", chart, "--input-tf", "15", "--script-tf", "15",
                       "--spill-dir", work, "--overrides", json.dumps({"commission_value": FEE})], 0)["trades"]
        config = dict(symbol="TEST:EXAMPLE", script_tf="15", timezone="UTC", chart_timezone="UTC",
                      session="24x7", syminfo=[], inputs=[], overrides=[("commission_value", FEE)])
        checked([live, "run", "--strategy", library, "--warmup", warmup, "--feed", feed, "--ledger", ledger,
                 "--mode", "bars", *config_args(config)])
        other, = checked([live, "report", "--ledger", ledger])["report"]["trades"]
    paid = one["qty"], one["commission"], one["entry_commission"]
    assert paid == (2, 2 * FEE, FEE), f"NOT COMPARED: expected 2 units and the fees of two orders, got {one}"
    alone = one.keys() - other.keys(), other.keys() - one.keys()
    assert alone == (BACKTEST_ALONE, LIVE_ALONE), f"FAIL: fields of one report alone, backtest and live: {alone}"
    differ = {name: (one[name], other[name]) for name in one.keys() & other.keys() if one[name] != other[name]}
    assert not differ, f"FAIL: values of the backtest and of the live run: {differ}"
    assert (one["side"], other["is_long"]) == ("long", 1), f"FAIL: the side is {one['side']}, {other['is_long']}"


if __name__ == "__main__":
    main(*sys.argv[1:])
