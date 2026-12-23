"""A bare ticker written in its listing's own letter case, requested the way
generated code requests it, in runs of docker/run_json.py as a process, or of
the native program that PINEFORGE_BARE_TICKER_RUNNER names.

The strategy library places its request of the bare ticker as generated code
places it: it asks whether the symbol string is the chart's (the engine's
chart_reads_bare_ticker() decides for the chart's bare ticker where the engine
defines its pro_name macro), then whether the symbol's data is installed, and
registers the request on the chart's own series, on the installed listing, or
not at all. On every chart bar it records the close the request reads;
--outputs writes those values into the report.

Every run installs two listings of one made-up ticker from --symbol-feeds,
each naming the first as the ticker's pro_name listing. All but the last give
the chart that ticker through the runner's syminfo strings:

  * the chart is the second listing, and its pro_name, from --syminfo, names
    the first: the request reads the first listing's closes, not the second
    listing's, not the chart's, never na;
  * the chart is the first listing (its tickerid and its pro_name, from
    --syminfo, are both the first listing): the request reads the chart's own
    closes through the chart's own registration, not either listing's feed;
  * as the first run, but the first listing carries no tickerid fact, so the
    resolved listing has no canonical fact and the chart test asks the engine
    whether the chart reads its bare ticker. The engine says no (the chart's
    pro_name names another listing) and the request reads the first listing's
    closes;
  * as the second run, but the first listing carries no tickerid fact: the
    chart test asks the engine, the engine says yes (the chart's pro_name is
    its own tickerid) and the request reads the chart's own closes, not either
    listing's feed;
  * as the fourth run, but nothing names the chart's ticker: it is what stands
    behind the colon of the chart's tickerid, and the request reads the chart's
    own closes.

Without the pro_name fact the bare ticker names no installed listing, and the
chart test's comparison it was finds the chart's own ticker: the first and the
third run read the chart's closes, so their value checks fail. The others read
the chart's closes there too, through that same comparison.

Made-up data only, written into the test's temporary folder.
"""

from __future__ import annotations

import json
import os
from pathlib import Path
import subprocess
import sys


ROOT = Path(__file__).resolve().parents[1]
MODULE = os.environ["PINEFORGE_BARE_TICKER_STRATEGY_SO"]
RUNNER = os.environ.get("PINEFORGE_BARE_TICKER_RUNNER")
PROGRAM = [RUNNER] if RUNNER else [sys.executable, "-B", str(ROOT / "docker" / "run_json.py")]

# The two listings of the made-up ticker: the first is its pro_name listing,
# the second is the chart's own unless a run sets another. The library writes
# the bare ticker as these keys spell it, and the chart's key as the second.
PRO_NAME_LISTING = "LISTA:MADEUP"
OTHER_LISTING = "LISTB:MADEUP"
TICKER = "MADEUP"

DAY_MS = 86_400_000
FIRST_OPEN_MS = 1_735_689_600_000  # 2025-01-01 00:00 UTC
HEADER = "timestamp,open,high,low,close,volume\n"

# Daily bars as (open, high, low, close), one per UTC day from FIRST_OPEN_MS.
CHART_BARS = (
    (20.0, 20.5, 19.5, 20.25),
    (21.0, 21.5, 20.5, 21.25),
    (22.0, 22.5, 21.5, 22.25),
    (23.0, 23.5, 22.5, 23.25),
    (24.0, 24.5, 23.5, 24.25),
)
PRO_NAME_LISTING_BARS = (
    (110.0, 111.0, 109.0, 110.5),
    (111.0, 112.0, 110.0, 111.5),
    (112.0, 113.0, 111.0, 112.5),
    (113.0, 114.0, 112.0, 113.5),
    (114.0, 115.0, 113.0, 114.5),
)
OTHER_LISTING_BARS = (
    (210.0, 211.0, 209.0, 210.75),
    (211.0, 212.0, 210.0, 211.75),
    (212.0, 213.0, 211.0, 212.75),
    (213.0, 214.0, 212.0, 213.75),
    (214.0, 215.0, 213.0, 214.75),
)

# The pro_name listing's facts: its tickerid (the engine's canonical fact) and
# its pro_name, which names itself. The third run leaves the tickerid out.
PRO_NAME_LISTING_FACTS = {"tickerid": PRO_NAME_LISTING, "pro_name": PRO_NAME_LISTING}
PRO_NAME_LISTING_FACTS_WITHOUT_TICKERID = {"pro_name": PRO_NAME_LISTING}

# The chart's ticker, set through the runner's syminfo strings.
CHART_TICKER = {"_pineforge_runner_syminfo": {"strings": {"ticker": TICKER}}}

# By hand. With lookahead off a chart bar reads the last requested bar that
# closed by the chart bar's close. A feed bar without a time_close closes one
# day after it opens, as the chart's daily bar does on a 24x7 UTC chart, so
# each chart bar reads the requested listing's bar of its own day. The chart's
# own daily series closes with each chart bar, so a request of it reads that
# chart bar's own close.
EXPECTED_OPEN_MS = [1_735_689_600_000, 1_735_776_000_000, 1_735_862_400_000,
                    1_735_948_800_000, 1_736_035_200_000]
EXPECTED_PRO_NAME_LISTING_CLOSES = [110.5, 111.5, 112.5, 113.5, 114.5]
EXPECTED_CHART_CLOSES = [20.25, 21.25, 22.25, 23.25, 24.25]


def bars_csv(path, bars):
    path.write_text(HEADER + "".join(
        f"{FIRST_OPEN_MS + day * DAY_MS},{o},{h},{l},{c},10\n"
        for day, (o, h, l, c) in enumerate(bars)), encoding="utf-8")
    return path


def write_inputs(tmp_path, chart_syminfo, pro_name_listing_facts=PRO_NAME_LISTING_FACTS):
    chart = bars_csv(tmp_path / "chart.csv", CHART_BARS)
    bars_csv(tmp_path / "pro_name_listing.csv", PRO_NAME_LISTING_BARS)
    bars_csv(tmp_path / "other_listing.csv", OTHER_LISTING_BARS)
    index = tmp_path / "symbols.json"
    index.write_text(json.dumps({"symbols": {
        PRO_NAME_LISTING: {
            "syminfo": pro_name_listing_facts,
            "feeds": {"1D": "pro_name_listing.csv"}},
        OTHER_LISTING: {
            "syminfo": {"tickerid": OTHER_LISTING, "pro_name": PRO_NAME_LISTING},
            "feeds": {"1D": "other_listing.csv"}},
    }}), encoding="utf-8")
    syminfo = tmp_path / "chart_syminfo.json"
    syminfo.write_text(json.dumps(chart_syminfo), encoding="utf-8")
    return chart, index, syminfo


def run_harness(chart, index, syminfo):
    return subprocess.run(
        [*PROGRAM,
         "--so", MODULE,
         "--ohlcv", str(chart),
         "--input-tf", "D",
         "--script-tf", "D",
         "--syminfo", str(syminfo),
         "--symbol-feeds", str(index),
         "--spill-dir", str(chart.parent),
         "--outputs"],
        capture_output=True, text=True, check=False)


def requested_closes(result):
    assert result.returncode == 0, (result.stdout, result.stderr)
    outputs = json.loads(result.stdout)["outputs"]
    assert outputs["bars"]["open_ms"] == EXPECTED_OPEN_MS
    (series,) = outputs["series"]
    assert series["output"] == "o0"
    return series["values"]


def test_harness_run_of_a_bare_ticker_reads_the_pro_name_listing(tmp_path):
    # The chart is the second listing; its pro_name names the first.
    chart_syminfo = {"pro_name": PRO_NAME_LISTING, **CHART_TICKER}
    values = requested_closes(run_harness(*write_inputs(tmp_path, chart_syminfo)))
    # Without the pro_name fact the request reads the chart's closes here.
    assert values == EXPECTED_PRO_NAME_LISTING_CLOSES
    for day, value in enumerate(values):
        assert value != OTHER_LISTING_BARS[day][3]
        assert value != CHART_BARS[day][3]


def test_harness_run_on_the_pro_name_listing_reads_the_chart(tmp_path):
    # The chart is the first listing: its pro_name equals its own tickerid.
    chart_syminfo = {"tickerid": PRO_NAME_LISTING, "pro_name": PRO_NAME_LISTING,
                     **CHART_TICKER}
    values = requested_closes(run_harness(*write_inputs(tmp_path, chart_syminfo)))
    assert values == EXPECTED_CHART_CLOSES
    for day, value in enumerate(values):
        assert value != PRO_NAME_LISTING_BARS[day][3]
        assert value != OTHER_LISTING_BARS[day][3]


def test_harness_run_without_the_listing_tickerid_asks_whether_the_chart_reads_its_ticker(
        tmp_path):
    # As the first run, but the first listing has no tickerid fact: the chart
    # test reaches the engine's answer for the chart's bare ticker.
    chart_syminfo = {"pro_name": PRO_NAME_LISTING, **CHART_TICKER}
    values = requested_closes(run_harness(*write_inputs(
        tmp_path, chart_syminfo, PRO_NAME_LISTING_FACTS_WITHOUT_TICKERID)))
    # Without the pro_name fact the request reads the chart's closes here.
    assert values == EXPECTED_PRO_NAME_LISTING_CLOSES
    for day, value in enumerate(values):
        assert value != OTHER_LISTING_BARS[day][3]
        assert value != CHART_BARS[day][3]


def test_harness_run_on_the_pro_name_listing_without_its_tickerid_asks_and_reads_the_chart(
        tmp_path):
    # As the second run, but the first listing has no tickerid fact: the chart
    # test reaches the engine's answer for the chart's bare ticker, which says
    # yes, because the chart's pro_name is its own tickerid.
    chart_syminfo = {"tickerid": PRO_NAME_LISTING, "pro_name": PRO_NAME_LISTING,
                     **CHART_TICKER}
    values = requested_closes(run_harness(*write_inputs(
        tmp_path, chart_syminfo, PRO_NAME_LISTING_FACTS_WITHOUT_TICKERID)))
    assert values == EXPECTED_CHART_CLOSES
    for day, value in enumerate(values):
        assert value != PRO_NAME_LISTING_BARS[day][3]
        assert value != OTHER_LISTING_BARS[day][3]


def test_harness_run_on_a_chart_that_names_only_its_tickerid_reads_the_chart(tmp_path):
    # As the fourth run without CHART_TICKER. A chart without a ticker is not
    # the requested symbol, and the request then reads the first listing.
    chart_syminfo = {"tickerid": PRO_NAME_LISTING, "pro_name": PRO_NAME_LISTING}
    values = requested_closes(run_harness(*write_inputs(
        tmp_path, chart_syminfo, PRO_NAME_LISTING_FACTS_WITHOUT_TICKERID)))
    assert values == EXPECTED_CHART_CLOSES
