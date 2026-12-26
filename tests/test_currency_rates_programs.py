# SPDX-License-Identifier: Apache-2.0
"""The three programs read the rates between two currencies from one list, `currency_rates`."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from native_live_chart_input_e2e import checked, config_args, require_refusal
from native_live_report_e2e import write_csv
from test_batch_missing_options import RUN_JSON, refused
from test_batch_missing_values import invoke

START, STEP = 1704067200000, 15 * 60_000
# The strategy buys on bars 1, 5 and 9 for 10000 of its account's money and sells on bars 3 and 7.
# An order fills at the next bar's open, so the last one never does.
BARS = [dict(ts_open=START + index * STEP, o=100, h=100, l=100, c=100, v=1) for index in range(10)]
# The account is in EUR. A symbol whose currency nobody names is in USD.
RECEIPT = json.dumps(dict(
    version=1, requests=[], unresolved=[],
    declarations=dict(calc_on_every_tick=False, calc_on_order_fills=False, process_orders_on_close=False,
                      use_bar_magnifier=False, fill_orders_on_standard_ohlc=False,
                      backtest_fill_limits_assumption=0, currency="currency.EUR", timeframe="",
                      timeframe_gaps=True, dynamic_requests=True, calc_on_every_history_tick=False),
    requirements=dict(auxiliary_security_feeds=False, native_security_feeds=False, fx_curve=True,
                      recorded_series=False, historical_probe_overrides=False, intrabar_persistence=False)))


def pair(one, other, *rates):
    """What one unit of `one` is worth in `other`: from bar 0 on, and the next rate from bar 4 on."""
    return {"from": one, "to": other, "times": [START + 4 * index * STEP for index in range(len(rates))],
            "rates": rates}


# 1 USD is 2 EUR, then 4 EUR: 10000 / (100 * 2) = 50 and 10000 / (100 * 4) = 25 units.
USD_EUR, SIZES = pair("USD", "EUR", 2, 4), [50, 25]
# The same rates the other way round: 1 / 0.5 = 2 and 1 / 0.25 = 4.
EUR_USD = pair("EUR", "USD", 0.5, 0.25)


def sizes(report):
    return [trade["qty"] for trade in report["trades"]]


def history(runner, library, work):
    chart, facts = work / "chart.csv", work / "facts.json"
    write_csv(chart, BARS)
    options = ["--so", library, "--ohlcv", chart, "--input-tf", "15", "--script-tf", "15",
               "--spill-dir", work, "--syminfo", facts]
    programs = [[runner, *options], [sys.executable, "-B", RUN_JSON, *options]]
    for symbol in ({}, {"currency": "USD"}):
        for rates in (USD_EUR, EUR_USD):
            facts.write_text(json.dumps({**symbol, "currency_rates": [rates]}))
            reports = [invoke(program, 0) for program in programs]
            assert [sizes(report) for report in reports] == [SIZES, SIZES], (symbol, rates, reports)
            one, other = (report["applied_runtime"]["syminfo"] for report in reports)
            assert one == other and len(one["currency_rates"]) == 1, (one, other)
    # Without a rate the account counts 1 to 1, 10000 / 100 = 100 units. The report says so, and the screen as well.
    facts.write_text(json.dumps({"currency": "USD"}))
    for program in programs:
        report, screen = refused(program, 0, PINEFORGE_TEST_RECEIPT=RECEIPT)
        assert sizes(report) == [100, 100], report["trades"]
        code = "account_currency_rate_missing"
        found = [each["args"] for each in report["diagnostics"]["warnings"] if each["code"] == code]
        assert len(found) == 1 and "it counts 1 to 1" in found[0]["hint"], report["diagnostics"]
        assert [line for line in screen.splitlines() if line.startswith("warning: ")] == [
            f"warning: {code}: {found[0]['hint']} (account_currency: EUR, symbol_currency: USD)"], screen
    for rates, said in ((dict(USD_EUR, rates=[2]), "syminfo.currency_rates must be a list of pairs"),
                        (pair("USD", "USD", 1), "the engine refused syminfo.currency_rates from USD to USD")):
        facts.write_text(json.dumps({"currency_rates": [rates]}))
        one, other = (refused(program, 1, PINEFORGE_TEST_RECEIPT=RECEIPT)[0] for program in programs)
        assert one == other, (one, other)
        assert one["error"].startswith(said), one
        assert (one["code"], one["args"]) == ("syminfo_unreadable", {"reason": "value_type"}), one


def live(runner, library, work):
    warmup, feed = work / "warmup.csv", work / "feed.jsonl"
    write_csv(warmup, BARS[:2])
    feed.write_text("".join(json.dumps(dict(type="bar", bar=bar)) + "\n" for bar in BARS[2:]))

    def command(name, mode="bars", **facts):
        config = dict(symbol="TEST:EXAMPLE", script_tf="15", timezone="UTC", chart_timezone="UTC",
                      session="24x7", syminfo=list(facts.items()), inputs=[], overrides=[])
        return [runner, "run", "--strategy", library, "--warmup", warmup, "--feed", feed,
                "--ledger", work / name, "--mode", mode, *config_args(config)]

    checked(command("taken", currency_rates=json.dumps([USD_EUR])))
    report = checked([runner, "report", "--ledger", work / "taken"])["report"]
    assert sizes(report) == SIZES, report["trades"]
    no_rate = ("close-only stream cannot honour compiled declaration: currency "
               "(the account is in EUR and the symbol in USD")
    # The warmup ends with bar 1. The first rate of `later` begins with bar 2.
    later = dict(USD_EUR, times=[time + 2 * STEP for time in USD_EUR["times"]])
    for name, rates, mode, said in (
            ("ticks", [USD_EUR], "ticks", no_rate), ("later", [later], "bars", no_rate),
            ("form", USD_EUR, "bars", "currency_rates must be a list of pairs"),
            ("same", [pair("USD", "USD", 1)], "bars", "strategy rejected the currency_rates from USD to USD")):
        args = command(name, mode, currency_rates=json.dumps(rates))
        result = subprocess.run(list(map(str, args)), text=True, capture_output=True)
        require_refusal(result, "pineforge-live: " + said)
        assert not list(work.glob(name + "*")), (name, "a refused run left a file")

    # A rate for the account needs no symbol code: 10000 / (100 * 0.5) = 200.
    receipt = json.loads(RECEIPT)
    receipt["declarations"]["currency"] = "currency.USD"
    os.environ["PINEFORGE_TEST_RECEIPT"] = json.dumps(receipt)
    checked(command("scalar", account_currency_fx="0.5"))
    report = checked([runner, "report", "--ledger", work / "scalar"])["report"]
    assert sizes(report) == [200, 200], report["trades"]


if __name__ == "__main__":
    os.environ["PINEFORGE_TEST_RECEIPT"] = RECEIPT
    case, *arguments = sys.argv[1:]
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        {"history": history, "live": live}[case](*arguments, Path(directory))
