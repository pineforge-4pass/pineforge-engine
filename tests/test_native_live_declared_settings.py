"""A live run takes the settings of strategy() and the facts of the symbol that a run over history takes, and
makes the same trades."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from native_live_chart_input_e2e import (chart_rows, checked, config_args, config_for, oracle_command,
                                         require_refusal)
from native_live_report_e2e import equal, write_csv

BARS = chart_rows("15")
WARMUP = 24
CONFIRMED = [dict(type="bar", bar=bar) for bar in BARS[WARMUP:]]
DEFAULTS = dict(calc_on_every_tick=False, calc_on_order_fills=False, process_orders_on_close=False,
                use_bar_magnifier=False, fill_orders_on_standard_ohlc=False,
                backtest_fill_limits_assumption=0, currency="currency.NONE", timeframe="",
                timeframe_gaps=True, dynamic_requests=True, calc_on_every_history_tick=False)


def declare(requests=(), **fields):
    """The strategy declares these fields, and the others as strategy() has them by default."""
    declarations = {**DEFAULTS, **fields}
    assert declarations.keys() == DEFAULTS.keys(), fields
    requirements = dict(auxiliary_security_feeds=False, native_security_feeds=False,
                        fx_curve=declarations["currency"] != "currency.NONE", recorded_series=False,
                        historical_probe_overrides=False, intrabar_persistence=False)
    os.environ["PINEFORGE_TEST_RECEIPT"] = json.dumps(dict(
        version=1, declarations=declarations, requests=list(requests), requirements=requirements, unresolved=[]))
    os.environ["PINEFORGE_TEST_CONFIRMED"] = json.dumps(dict(
        version=1, requests=[dict(request, expression="close") for request in requests],
        orders=["entry:market"], intrabar_persistence=False))


def run_live(root, runner, library, config, ledger, mode, events, rows=BARS):
    warmup, feed = root / "warmup.csv", root / "feed.jsonl"
    write_csv(warmup, rows[:WARMUP])
    feed.write_text("".join(json.dumps(event) + "\n" for event in events))
    command = [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed,
               "--ledger", ledger, "--mode", mode] + config_args(config)
    return subprocess.run(list(map(str, command)), text=True, capture_output=True)


def history(root, oracle, library, config, rows=BARS):
    """The report of a run over all bars."""
    bars, settings = root / "all.csv", root / "config.json"
    write_csv(bars, rows)
    settings.write_text(json.dumps(config))
    report = checked(oracle_command(oracle, library, bars, settings, root / "actions.jsonl", "15"))
    assert report["trades_len"] > 0, "a run over history without a trade"
    return report


def live(root, runner, library, config, name, mode="bars", events=CONFIRMED, notices=(), rows=BARS):
    """The report of a live run that prints each of `notices`."""
    ledger = root / f"{name}.sqlite"
    result = run_live(root, runner, library, config, ledger, mode, events, rows)
    assert result.returncode == 0, (name, result.stderr)
    for notice in notices:
        assert f"pineforge-live: notice: {notice}" in result.stderr, (name, result.stderr)
    return checked([runner, "report", "--ledger", ledger])["report"]


def taken(root, runner, oracle, library, config, name, **options):
    """Runs the bars over history and live, asks for the same report, and returns it."""
    report = history(root, oracle, library, config)
    equal(report, live(root, runner, library, config, name, **options), name)
    return report


def refused(root, runner, library, config, name, reason, mode="bars"):
    """The live run says why, before it writes a file."""
    ledger = root / f"{name}.sqlite"
    result = run_live(root, runner, library, config, ledger, mode, CONFIRMED)
    require_refusal(result, "pineforge-live: close-only stream cannot honour compiled declaration: " + reason)
    assert not list(root.glob(ledger.name + "*")), (name, "a refused run left a file")


def currency(root, runner, oracle, library):
    # A symbol whose currency nobody names is in USD.
    for code, named in (("USD", []), ("EUR", [["currency", "EUR"]])):
        config = config_for("15")
        config["syminfo"] += named
        reports = []
        for spelling in ("currency.NONE", "currency." + code, code):
            declare(currency=spelling)
            reports.append(taken(root, runner, oracle, library, config, f"{spelling}-on-{code}"))
        equal(reports[0], reports[1], "the symbol's currency, named")
        equal(reports[0], reports[2], "the symbol's currency, named as a plain text")
    for spelling in ("currency.EUR", "EUR"):
        declare(currency=spelling)
        refused(root, runner, library, config_for("15"), f"{spelling}-without-a-rate",
                "currency (the account is in EUR and the symbol in USD")


def switches(root, runner, oracle, library):
    config = config_for("15")
    declare()
    plain = history(root, oracle, library, config)
    # Nothing here has bars inside a chart bar, and the chart has the market's own bars.
    for name, notices in (("use_bar_magnifier", ["use_bar_magnifier (works on history only); the warmup runs without it"]),
                          ("fill_orders_on_standard_ohlc", [])):
        declare(**{name: True})
        equal(plain, taken(root, runner, oracle, library, config, name, notices=notices), name)
    # The warmup has history ticks and the new bars don't. With them this script sends its orders at the opens of
    # bars 1, 3, 5 and so on, and they fill there. Without them it sends the orders on the closes of these bars,
    # and they fill at the next opens. The warmup ends with bar 23 and no position, so the next entry fills on bar 26.
    # expectation corrected: the trades without the switch -> these, because the warmup is history
    # (docs/pages/streaming.md, "every confirmed historical input bar").
    name = "calc_on_every_history_tick"
    declare(**{name: True})
    start = BARS[WARMUP]["ts_open"]
    expected = [trade for trade in history(root, oracle, library, config)["trades"] if trade["entry_time"] < start]
    expected += [trade for trade in plain["trades"] if trade["entry_time"] >= start]
    equal([BARS[index]["ts_open"] for index in (1, 5, 9, 13, 17, 21, 26, 30)],
          [trade["entry_time"] for trade in expected[:8]], "entries")
    notices = [name + " (works on history only); the warmup has it and new bars don't"]
    equal(expected, live(root, runner, library, config, name, notices=notices)["trades"], name)

    declare(calc_on_every_tick=True)
    refused(root, runner, library, config, "each-trade-on-bars",
            "calc_on_every_tick (needs the trades inside a bar: --mode ticks)")
    # Bars 24 to 27 with three trades each, five minutes apart, at 100, 101 and so on up to 111. Bar 25 sends the
    # entry at its first trade, 103, and the next one, 104, fills it. Bar 27 closes at 109 and 110 the same way.
    # A calculation at the end of the bar would fill at 106, the first trade of bar 26. History ticks change nothing here.
    part = 5 * 60000
    trades = [dict(type="tick", ts=bar["ts_open"] + at * part, seq=3 * index + at + 1, price=100 + 3 * index + at, qty=1)
              for index, bar in enumerate(BARS[WARMUP:WARMUP + 4]) for at in range(3)]
    trades.append(dict(type="time", ts=BARS[WARMUP + 4]["ts_open"]))
    for on in (False, True):
        declare(calc_on_every_tick=True, calc_on_every_history_tick=on)
        last = live(root, runner, library, config, f"each-trade-{on}", mode="ticks", events=trades)["trades"][-1]
        equal(dict(entry_price=104.0, entry_time=BARS[25]["ts_open"] + part,
                   exit_price=110.0, exit_time=BARS[27]["ts_open"] + part),
              {field: last[field] for field in ("entry_price", "entry_time", "exit_price", "exit_time")}, "last trade")
    # The size of that entry says what the script kept. Each calculation starts from the script as the bar before
    # left it (docs/order-machine.md: "Pine restores `var` to the end of the preceding bar and keeps `varip`"), so
    # at the first trade of bar 25 a var, an array and an object's field have counted 26 bars each. The average of
    # two closes is (102 + 103) / 2. A varip has counted 24 calculations in the warmup, 4 on bar 24 (three trades
    # and the close) and this one: 3 * 26 + 102.5 + 29 / 8 = 184.125.
    config["inputs"] = [["Counts", "true"]]
    declare(calc_on_every_tick=True)
    last = live(root, runner, library, config, "each-trade-counts", mode="ticks", events=trades)["trades"][-1]
    equal([BARS[25]["ts_open"] + part, 184.125], [last["entry_time"], last["qty"]], "size of the last trade")
    config["inputs"] = []

    reason = "calc_on_order_fills (a fill starts no calculation in a live run)"
    declare(calc_on_order_fills=True)
    for mode in ("bars", "ticks"):
        refused(root, runner, library, config, f"each-fill-{mode}", reason, mode)
    declare()
    config["overrides"].append(["calc_on_order_fills", "true"])
    refused(root, runner, library, config, "each-fill-by-override", reason)


def fill_limits(root, runner, oracle, library):
    # The entry is a limit 1.95 below the close. After a rise the next low is 2.00 below that close, 5 ticks of
    # 0.01 past the limit: enough where 0 ticks are asked for, not where 7 are.
    name = "backtest_fill_limits_assumption"
    config = config_for("15")
    config["syminfo"][0] = ["mintick", "0.01"]
    config["inputs"] = [["Below", "1.95"]]
    declare()
    plain = history(root, oracle, library, config)
    declare(**{name: 7})
    declared = taken(root, runner, oracle, library, config, "declared")
    assert declared["trades"] != plain["trades"], "no limit that is passed by less than 7 ticks"
    declare()
    config["overrides"].append([name, "7"])
    equal(declared, taken(root, runner, oracle, library, config, "given"), "the same number, declared and given")


def open_market(root, runner, oracle, library):
    # The script reads the close of each hour. This zone is 5:30 ahead of UTC, so its hours hold other bars.
    declare(requests=[dict(function="request.security", symbol="syminfo.tickerid", timeframe="60",
                           lookahead="barmerge.lookahead_off", gaps="barmerge.gaps_off", heikinashi=False,
                           feed="chart")])
    config = config_for("15")
    in_utc = history(root, oracle, library, config)
    config.update(timezone="Asia/Kolkata", chart_timezone="America/New_York")
    # Two spellings of a market that never closes.
    for hours in ("24x7", "0000-2400:1234567"):
        config["session"] = hours
        report = taken(root, runner, oracle, library, config, f"open-{hours[:4]}")
        assert report["trades"] != in_utc["trades"], "the same trades as with the hours of UTC"
    # A market with a close takes the request, too.
    rows, config = chart_rows("15", session=True), config_for("15", session=True)
    report = history(root, oracle, library, config, rows)
    events = [dict(type="bar", bar=bar) for bar in rows[WARMUP:]]
    equal(report, live(root, runner, library, config, "with-a-close", events=events, rows=rows), "with a close")


def record(root, runner, oracle, library):
    # An entry's size is 8 + 9 + 9 + 12 + 11 letters and 100 + 25 + 40, which is 214.
    fields = dict(session_kind="extended", regular_hours="0930-1600", extended_hours="0400-2000",
                  pro_name="MAIN:LANTERN", sector="Paper goods", pricescale="100", minmove="25", employees="40")
    config = config_for("15")
    config["inputs"] = [["Reads", ",".join(fields)]]
    # The script starts with the third bar. It sends its first entry on the fourth, and the fifth one fills it.
    start = str(BARS[2]["ts_open"])
    config["syminfo"] += [*map(list, fields.items()), ["series_origin_ms", start], ["security_range_start_ms", start],
                          ["variable_tick_size", "0.25 1000 0.5"]]
    declare()
    trades = taken(root, runner, oracle, library, config, "record", notices=[
        f"--syminfo {name} is no field that this runner knows" for name in ("pro_name", "sector", "employees")])["trades"]
    assert trades[0]["entry_time"] == BARS[4]["ts_open"], trades[0]
    assert {trade["qty"] for trade in trades} == {214}, trades[0]


CASES = dict(currency=currency, switches=switches, fill_limits=fill_limits, open_market=open_market, record=record)


def main():
    case, runner, oracle, library = sys.argv[1:]
    with tempfile.TemporaryDirectory(prefix=f"declared-{case}-") as directory:
        CASES[case](Path(directory), runner, oracle, library)
    print(f"declared {case} PASS", flush=True)


if __name__ == "__main__":
    main()
