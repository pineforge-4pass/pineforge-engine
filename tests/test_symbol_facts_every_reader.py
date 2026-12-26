# SPDX-License-Identifier: Apache-2.0
"""One file with the facts of a symbol gives a strategy the same facts in pineforge-run, in docker/run_json.py and in
pineforge-live, and a file that one of them refuses is refused by all three.

  python3 tests/test_symbol_facts_every_reader.py same|refused PINEFORGE-RUN PINEFORGE-LIVE LIBRARY
"""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from native_live_report_e2e import write_csv
from test_market_profiles import DOCKER, bars

# A fact of each kind that a file can hold: the texts and the numbers that the engine knows, both lists of days, the
# steps by price, the rates between two currencies, and names that only a script reads.
FULL = {
    "tickerid": "MADEUP:ONE", "type": "stock", "currency": "GBP", "basecurrency": "", "description": "A made-up share",
    "pro_name": "MADEUP:ONE1!", "country": "GB", "timezone": "Etc/GMT+5", "session": "0900-1500",
    "session_kind": "regular",
    "regular_hours": "0900-1500", "extended_hours": "0700-1800", "mintick": "0.05", "pointvalue": 2,
    "mincontract": 0.001, "pricescale": 100, "minmove": 5, "margin_long": 50.5, "closing_prints": True,
    "variable_tick_size": "0.05  10 0.1", "session_holidays": [20300110, 20300111],
    "session_corrections": [[20300115, "0900-1200"], [20300116, "dayoff"]],
    "currency_rates": [{"from": "GBP", "to": "JPY", "times": [1893456000000], "rates": [187.25]}],
    "sector": "water", "founded": 1901, "share": 0.1, "code": "5", "nothing": None, "empty": "",
}
# What the strategy has then. The 16th is a day off by its word, and the minimum gives the step of the quantity.
EXPECTED = {
    "tickerid": "MADEUP:ONE", "ticker": "ONE", "type": "stock", "currency": "GBP", "country": "GB",
    "timezone": "Etc/GMT+5", "session": "0900-1500", "session_kind": "regular", "regular_hours": "0900-1500",
    "extended_hours": "0700-1800", "mintick": 0.05, "pointvalue": 2, "qty_step": 0.001,
    "session_holidays": [20300110, 20300111, 20300116], "session_corrections": ["20300115 0900-1200"],
    "price_steps": [0.05, 0.1], "price_limits": [10], "one GBP in JPY": 187.25,
    "number pricescale": 100, "number minmove": 5, "number margin_long": 50.5, "number closing_prints": 1,
    "text pro_name": "MADEUP:ONE1!", "text sector": "water", "number founded": 1901, "text founded": "",
    "text code": "5", "number code": None,
}
NAMES = ("mincontract,pricescale,minmove,margin_long,closing_prints,pro_name,sector,founded,share,code,nothing,empty,"
         "odd,type,trades_at_zero")
SAME = [
    ("each kind of fact", FULL, EXPECTED),
    ("each closing print", {"closing_prints": "all"}, {"number closing_prints": 2}),
    ("the last closing print of a day", {"closing_prints": "last"}, {"number closing_prints": 1}),
    # The programs go by this word themselves. A script gets no such number.
    ("whether the market trades at 0", {"trades_at_zero": True, "syminfo_metadata": {"trades_at_zero": "yes"}},
     {"number trades_at_zero": None}),
    ("inside the member syminfo", {"syminfo": {"type": "stock", "mintick": 0.25}, "profile": {"name": "Made up"}},
     {"type": "stock", "mintick": 0.25}),
    ("numbers in the table syminfo_metadata", {"mintick": 0.25, "syminfo_metadata": {
        "pricescale": 4, "minmove": "1", "founded": 1901, "mintick": 3, "qty_step": 3}},
     {"mintick": 0.25, "number minmove": 1}),
    # TradingView's manual, "Chart information": syminfo.mintick = syminfo.minmove / syminfo.pricescale.
    ("the two counts of a price step alone", {"pricescale": 100000, "minmove": 1},
     {"mintick": 0.00001, "number pricescale": 100000, "number minmove": 1}),
    # A number under the name of a text and a text under the name of a number, or a value that is neither.
    ("values of a wrong type", {
        "type": 5, "pricescale": "100", "odd": True, "sector": {"name": "water"}, "founded": [1901]}, {}),
    ("nothing", {}, {}),
]
REFUSED = [
    ("a text that is no text", {"country": 1}, "syminfo.country must be text"),
    ("another kind of session", {"session_kind": "long"}, "syminfo.session_kind must be regular or extended"),
    ("a step that is no number", {"mintick": "small"}, 'syminfo.mintick must be a number, got "small"'),
    ("a step of zero", {"mintick": 0}, "syminfo.mintick must be positive, got 0"),
    ("a value below zero", {"pointvalue": -1}, "syminfo.pointvalue must be positive, got -1"),
    ("a quantity in quotes", {"qty_step": "0.001"}, 'syminfo.qty_step must be a positive finite number, got "0.001"'),
    ("a minimum of zero", {"mincontract": 0}, "syminfo.mincontract must be a positive finite number, got 0"),
    ("half a millisecond", {"series_origin_ms": 1.5},
     "syminfo.series_origin_ms must be a positive JSON integer, got 1.5"),
    ("one day off without a list", {"session_holidays": 20300110}, "syminfo.session_holidays must be an array"),
    ("a day off in quotes", {"session_holidays": ["20300110"]}, "invalid syminfo.session_holidays date"),
    ("a day without its hours", {"session_corrections": [[20300110]]}, "expected [yyyymmdd, session]"),
    ("rates without a list", {"currency_rates": {}}, "syminfo.currency_rates must be a list of pairs"),
    ("steps that end with a price", {"variable_tick_size": "0.01 10"}, None),  # the words are not the same
    # expectation corrected: with the word "last", because each of the three knows it now (runner/README.md, "Warmup and
    # feeds").
    ("a word for closing prints", {"closing_prints": "sometimes"},
     'syminfo.closing_prints must be true, false, "last" or "all", got "sometimes"'),
    ("a word for trades at 0", {"trades_at_zero": "often"},
     'syminfo.trades_at_zero must be true or false, got "often"'),
    ("no object", [1], "the syminfo is not a JSON object"),
]


def answers(runner, program, library, work, record):
    """Of each program its exit code, what it says and the facts that have reached the strategy."""
    chart, feed, file = work / "chart.csv", work / "feed.jsonl", work / "symbol.json"
    write_csv(chart, bars(0))
    feed.write_text("")
    file.write_text(json.dumps(record))
    history = ["--so", library, "--ohlcv", chart, "--input-tf", "60", "--script-tf", "60", "--spill-dir", work]
    record = record.get("syminfo", record) if isinstance(record, dict) else {}
    symbol = [] if "tickerid" in record else ["--symbol", "UNKNOWN"]
    for name, command in {
            "pineforge-run": [runner, *history],
            "run_json.py": [sys.executable, "-B", DOCKER / "run_json.py", *history],
            "pineforge-live": [program, "run", "--strategy", library, "--warmup", chart, "--feed", feed, "--mode",
                               "bars", "--script-tf", "60", "--ledger", work / "ledger", *symbol]}.items():
        reached = work / "reached.json"
        for old in (reached, *work.glob("ledger*")):
            old.unlink(missing_ok=True)
        result = subprocess.run(list(map(str, [*command, "--syminfo", file])), capture_output=True, text=True,
                                env={**os.environ, "PINEFORGE_TEST_FACTS": str(reached), "PINEFORGE_TEST_NAMES": NAMES})
        yield (name, result.returncode, result.stdout + result.stderr,
               json.loads(reached.read_text()) if reached.exists() else None)


def same(*programs, work):
    for what, record, expected in SAME:
        first = None
        for name, code, said, facts in answers(*programs, work, record):
            assert code == 0 and facts is not None, (what, name, code, said[-2000:])
            first = first or facts
            different = {key: (first.get(key), facts.get(key)) for key in {*first, *facts}
                         if first.get(key) != facts.get(key)}
            assert not different, (what, "pineforge-run and", name, different)
        wrong = {key: (value, first[key]) for key, value in expected.items() if first[key] != value}
        assert not wrong, (what, "expected and got", wrong)


def refused(*programs, work):
    for what, record, words in REFUSED:
        for name, code, said, facts in answers(*programs, work, record):
            assert code not in (0, None) and facts is None, (what, name, code, facts, said[-2000:])
            said = said.replace('\\"', '"')  # a report writes the quotes of a text with a backslash
            assert words is None or words in said, (what, name, "expected", words, "got", said[-2000:])


if __name__ == "__main__":
    case, *arguments = sys.argv[1:]
    with tempfile.TemporaryDirectory(dir=Path.cwd()) as directory:
        {"same": same, "refused": refused}[case](*map(Path, arguments), work=Path(directory))
