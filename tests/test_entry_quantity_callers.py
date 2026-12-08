"""Issue #716 entry patterns through the production JSON and LIVE callers.

The modules are hand-written translations of the two literal entry patterns,
not codegen or parser tests. They link the real PineStrategyHost/runtime and
provide no metadata setter, quantity calculator, stream implementation or
report accessor. CTest must supply both CMake-built modules.

The sizing rules were measured on TradingView with an owned script (2026-11-02). The
record and its values are kept in the private fixtures. The bars and inputs
here are invented.

Every caller row uses the same four invented bars. Quantity-step flooring,
minimum-contract precedence, affordability, and gridless sizing use Decimal
arithmetic.
"""
from dataclasses import dataclass
import csv
from decimal import Decimal, ROUND_FLOOR
import json
import os
from pathlib import Path
import subprocess
import sys

import pytest


ROOT = Path(__file__).resolve().parents[1]
STEP = Decimal("2")
EXPLICIT = "7"
TRADE_COLUMNS = ["Trade #", "Type", "Time", "Price",
                 "Size (qty)", "Size (value)", "Return %"]


@dataclass(frozen=True)
class Case:
    pattern: str
    metadata: dict
    grid: Decimal | None
    capital: str = "47"
    explicit_control: bool = False
    fill_open: str = "7"


DECLARATIONS = (
    ("step-only", {"qty_step": 2.0}),
    ("minimum-only", {"mincontract": 2.0}),
    ("explicit-first", {"qty_step": 2.0, "mincontract": 4.0}),
    ("minimum-first", {"mincontract": 4.0, "qty_step": 2.0}),
)
CASES = [
    pytest.param(Case(pattern, metadata, STEP),
                 id=f"{item}-{name}")
    for pattern, item in (("percent", "item1"), ("explicit", "item2"))
    for name, metadata in DECLARATIONS
] + [
    pytest.param(Case("percent", {}, None), id="item1-gridless-declined"),
    pytest.param(Case("explicit", {}, None, capital="100"), id="item2-gridless-raw"),
    pytest.param(Case("percent", {"qty_step": 2.0}, STEP, capital="31"),
                 id="item1-affordable-control"),
    pytest.param(Case("percent", {"qty_step": 2.0}, STEP, capital="13",
                      fill_open="8"),
                 id="item1-unaffordable-control"),
    pytest.param(Case("percent", {"qty_step": 2.0}, STEP, explicit_control=True),
                 id="item1-explicit-control"),
]


def required_file(variable):
    value = os.environ.get(variable)
    assert value, f"CTest must supply {variable}"
    path = Path(value)
    assert path.is_file(), f"required CMake-built fixture is missing: {path}"
    return path


@pytest.fixture(scope="module")
def modules():
    return {
        "percent": required_file("PINEFORGE_ENTRY_PERCENT_LIBRARY"),
        "explicit": required_file("PINEFORGE_ENTRY_EXPLICIT_LIBRARY"),
    }


def bars_for(case):
    hour = 3_600_000
    return [
        {"timestamp": str(hour), "open": "4", "high": "5", "low": "3",
         "close": "4", "volume": "10"},
        {"timestamp": str(2 * hour), "open": "5", "high": "7", "low": "4",
         "close": "6", "volume": "10"},
        {"timestamp": str(3 * hour), "open": case.fill_open, "high": "9",
         "low": "4", "close": case.fill_open, "volume": "10"},
        {"timestamp": str(4 * hour), "open": "8", "high": "9", "low": "7",
         "close": "8", "volume": "10"},
    ]


def write_csv(path, rows):
    with path.open("w", newline="", encoding="utf-8") as handle:
        writer = csv.DictWriter(handle, fieldnames=rows[0].keys())
        writer.writeheader()
        writer.writerows(rows)


def checked_json(command):
    result = subprocess.run(list(map(str, command)), cwd=ROOT,
                            capture_output=True, text=True)
    observed = f"command={command!r}\nstdout={result.stdout}\nstderr={result.stderr}"
    # A LIVE refusal of mincontract is a caller admission failure, not a
    # quantity observation. Missing modules/import/build failures are setup
    # failures and must never be reported as the intended quantity RED.
    assert result.returncode == 0, observed
    document = json.loads(result.stdout)
    assert "error" not in document, observed
    return document


class FixtureRowWidthError(ValueError):
    """A fixture data row does not have exactly the header's field count."""


def read_trade_fixture(path):
    """Parse a trade fixture CSV: exact header, then every row's width.

    All data rows are width-checked before any row is returned, so no
    caller ever consumes a row from a malformed fixture.
    """
    with Path(path).open(newline="", encoding="utf-8") as handle:
        records = list(csv.reader(handle))
    assert records, f"empty trade fixture: {path}"
    header, data = records[0], records[1:]
    assert header == TRADE_COLUMNS, (path, header)
    for number, record in enumerate(data, start=2):
        if len(record) != len(header):
            raise FixtureRowWidthError(
                f"{path}: line {number} has {len(record)} fields, "
                f"header has {len(header)}")
    return [dict(zip(header, record)) for record in data]


def quantity_contract(case, rows):
    capital = Decimal(case.capital)
    explicit = case.pattern == "explicit" or case.explicit_control
    raw = Decimal(EXPLICIT) if explicit else capital / Decimal(rows[1]["close"])
    quantity = raw if case.grid is None else (
        (raw / case.grid).to_integral_value(rounding=ROUND_FLOOR) * case.grid
    )
    affordable = quantity > 0 and quantity * Decimal(rows[2]["open"]) <= capital
    return quantity, affordable


def assert_values(case, rows, trades, history):
    quantity, affordable = quantity_contract(case, rows)
    assert history == (len(rows), len(rows))
    # A declared step floors the quantity before the next-open affordability
    # check; a gridless row retains the raw quantity.
    assert len(trades) == (1 if affordable else 0), (case, quantity, trades)
    if not affordable:
        return
    trade = trades[0]
    actual = Decimal(str(trade["qty"]))
    tolerance = Decimal("0.01")
    # The intended item-2 RED is the extra digits kept, not a runner error.
    assert abs(actual - quantity) <= tolerance, (case, quantity, trade)
    assert Decimal(str(trade["entry_price"])) == Decimal(rows[2]["open"])
    assert trade["entry_time"] == int(rows[2]["timestamp"])
    assert trade["entry_bar_index"] == 2
    assert trade["exit_time"] == int(rows[-1]["timestamp"])
    assert Decimal(str(trade["exit_price"])) == Decimal(rows[-1]["close"])
    assert trade["open_at_end"] in (True, 1)


GOOD_ROW = ["1", "Entry long", "3000", "5", "6", "30", "0"]
WIDTH_CASES = [
    pytest.param(GOOD_ROW + ["extra"], id="trailing-field"),
    pytest.param(GOOD_ROW[:-1], id="missing-field"),
    pytest.param(GOOD_ROW + [""], id="blank-extra-field"),
]


def write_fixture(path, records):
    with path.open("w", newline="", encoding="utf-8") as handle:
        csv.writer(handle).writerows(records)
    return path


def test_fixture_parser_accepts_correct_width(tmp_path):
    path = write_fixture(tmp_path / "good.csv",
                         [TRADE_COLUMNS, GOOD_ROW, GOOD_ROW])
    assert read_trade_fixture(path) == [dict(zip(TRADE_COLUMNS, GOOD_ROW))] * 2


@pytest.mark.parametrize("bad_row", WIDTH_CASES)
def test_fixture_parser_rejects_row_width(tmp_path, bad_row):
    # Same file shape as the accepted control: existing file, exact header,
    # a valid first row; only the second data row's width differs.
    path = write_fixture(tmp_path / "bad.csv",
                         [TRADE_COLUMNS, GOOD_ROW, bad_row])
    assert path.is_file()
    with pytest.raises(FixtureRowWidthError) as raised:
        read_trade_fixture(path)
    assert f"line 3 has {len(bad_row)} fields" in str(raised.value)
    assert f"header has {len(TRADE_COLUMNS)}" in str(raised.value)


@pytest.mark.parametrize("case", CASES)
def test_json_entry_quantity(modules, tmp_path, case):
    rows = bars_for(case)
    bars, metadata = tmp_path / "bars.csv", tmp_path / "syminfo.json"
    write_csv(bars, rows)
    metadata.write_text(json.dumps({"syminfo": {
        "mintick": 0.01, "pointvalue": 1, "timezone": "UTC", "session": "24x7",
        **case.metadata,
    }}), encoding="utf-8")
    document = checked_json([
        sys.executable, "-B", ROOT / "docker/run_json.py",
        "--so", modules[case.pattern], "--ohlcv", bars,
        "--input-tf", "60", "--script-tf", "60", "--bar-magnifier", "false",
        "--syminfo", metadata, "--overrides", json.dumps({"initial_capital": case.capital}),
        "--inputs", json.dumps({"Quantity": EXPLICIT}
                               if case.pattern == "explicit" or case.explicit_control else {}),
    ])
    assert_values(case, rows, document["trades"], (
        document["diagnostics"]["input_bars_processed"],
        document["diagnostics"]["script_bars_processed"],
    ))
    assert document["equity_curve"][0]["equity"] == float(case.capital)
    for trade in document["trades"]:
        assert trade["side"] == "long" and trade["entry_incarnation"] > 0


@pytest.mark.parametrize("case", CASES)
def test_live_entry_quantity(modules, tmp_path, case):
    runner = required_file("PINEFORGE_ENTRY_LIVE_RUNNER")
    rows = bars_for(case)
    warmup, feed, ledger = (tmp_path / name for name in
                             ("warmup.csv", "feed.jsonl", "ledger.sqlite"))
    # The signal is in the live leg, not historical warmup.
    write_csv(warmup, rows[:1])
    with feed.open("w", encoding="utf-8") as handle:
        for row in rows[1:]:
            bar = dict(zip(("o", "h", "l", "c", "v"),
                           (float(row[key]) for key in
                            ("open", "high", "low", "close", "volume"))))
            bar["ts_open"] = int(row["timestamp"])
            handle.write(json.dumps({"type": "bar", "bar": bar}) + "\n")
    command = [
        runner, "run", "--strategy", modules[case.pattern],
        "--warmup", warmup, "--feed", feed, "--ledger", ledger,
        "--mode", "bars", "--input-tf", "60", "--script-tf", "60",
        "--symbol", "synthetic", "--timezone", "UTC",
        "--chart-timezone", "UTC", "--session", "24x7",
        "--override", f"initial_capital={case.capital}",
        "--syminfo", "mintick=0.01", "--syminfo", "pointvalue=1",
    ]
    for key, value in case.metadata.items():
        command += ["--syminfo", f"{key}={value}"]
    if case.pattern == "explicit" or case.explicit_control:
        command += ["--input", f"Quantity={EXPLICIT}"]
    checked_json(command)
    snapshot = checked_json([runner, "report", "--ledger", ledger])
    report = snapshot["report"]
    assert_values(case, rows, report["trades"], (
        report["input_bars_processed"], report["script_bars_processed"],
    ))
    assert report["equity_curve"][0]["equity"] == float(case.capital)
    for trade in report["trades"]:
        assert trade["is_long"] == 1
    assert snapshot["closed_trades"] == []
