import base64
import contextlib
import ctypes
import hashlib
import io
import json
import struct
import sys
import types
from pathlib import Path

import pytest
import run_json  # docker/ is on sys.path in the engine test env


def test_apply_syminfo_calls_setters(tmp_path):
    calls = {}
    lib = types.SimpleNamespace(
        strategy_set_syminfo_mintick=lambda s, v: calls.setdefault("mintick", v),
        strategy_set_syminfo_pointvalue=lambda s, v: calls.setdefault("pointvalue", v),
        strategy_set_syminfo_timezone=lambda s, v: calls.setdefault("tz", v),
        strategy_set_syminfo_session=lambda s, v: calls.setdefault("session", v),
    )
    p = tmp_path / "syminfo.json"
    p.write_text(json.dumps({"syminfo": {"mintick": 0.5, "pointvalue": 2.0,
                                          "timezone": "UTC", "session": "24x7"}}))
    run_json.apply_syminfo(lib, object(), p)
    assert calls == {"mintick": 0.5, "pointvalue": 2.0, "tz": b"UTC", "session": b"24x7"}


# syminfo.mincontract (the instrument's lot size) is the engine's lot grid: set as the
# metadata keys qty_step and mincontract before the other setters; absent or null changes
# nothing; anything but a positive finite JSON number is a structured failure.

SETTERS = ("strategy_set_syminfo_metadata", "strategy_set_syminfo_mintick",
           "strategy_set_syminfo_pointvalue", "strategy_set_syminfo_timezone",
           "strategy_set_syminfo_session")
CORE = ("pf_abi_version", "strategy_create", "strategy_set_input", "strategy_set_override",
        "run_backtest_full", "strategy_free", "report_free")
FOUR = {"mintick": 0.5, "pointvalue": 2, "timezone": "UTC", "session": "24x7"}
ST = 7
FOUR_CALLS = [("strategy_set_syminfo_mintick", ST, 0.5),
              ("strategy_set_syminfo_pointvalue", ST, 2.0),
              ("strategy_set_syminfo_timezone", ST, b"UTC"),
              ("strategy_set_syminfo_session", ST, b"24x7")]
BAD_LOT = "syminfo.mincontract must be a positive finite number, got "


class FakeLib:
    """A strategy library stand-in: each named symbol records (name, *args); a name
    left out fails hasattr like a missing export."""

    def __init__(self, names, returns=None):
        self.calls = []
        for name in names:
            setattr(self, name, self._fn(name, (returns or {}).get(name)))

    def _fn(self, name, result):
        def call(*args):
            self.calls.append((name,) + args)
            return result
        return call


def write(tmp_path, doc, name="syminfo.json"):
    p = tmp_path / name
    p.write_text(json.dumps(doc))
    return p


def fake_lib(setters=SETTERS):
    # strategy_create returns a handle: run_json refuses a NULL one before any setter.
    return FakeLib(CORE + tuple(setters), {"pf_abi_version": run_json.EXPECTED_PF_ABI,
                                           "strategy_create": ST})


@pytest.mark.parametrize("doc,lot", [
    (dict(FOUR, mincontract=0.25), 0.25),
    ({"syminfo": dict(FOUR, mincontract=1e-05)}, 1e-05),
    (dict(FOUR, mincontract=1), 1.0),
], ids=["flat", "wrapped", "integer"])
def test_mincontract_sets_the_lot_grid_before_the_other_setters(tmp_path, doc, lot):
    lib = FakeLib(SETTERS)
    got = run_json.apply_syminfo(lib, ST, write(tmp_path, doc))
    assert lib.calls == [("strategy_set_syminfo_metadata", ST, b"qty_step", lot),
                         ("strategy_set_syminfo_metadata", ST, b"mincontract", lot)] + FOUR_CALLS
    assert all(type(c[3]) is float for c in lib.calls[:2])
    assert got == {"qty_step": lot, "mincontract": lot}
    assert all(type(v) is float for v in got.values())  # an integer mincontract is recorded as a float


@pytest.mark.parametrize("setters", [SETTERS, SETTERS[1:]], ids=["setter", "no-setter"])
@pytest.mark.parametrize("doc", [
    dict(FOUR),
    dict(FOUR, mincontract=None),
    {"syminfo": dict(FOUR, mincontract=None)},
], ids=["absent", "null", "wrapped-null"])
def test_mincontract_absent_or_null_applies_no_grid(tmp_path, doc, setters):
    lib = FakeLib(setters)
    assert run_json.apply_syminfo(lib, ST, write(tmp_path, doc)) == {}
    assert lib.calls == FOUR_CALLS


def test_syminfo_error_is_a_value_error():
    assert issubclass(run_json.SyminfoError, ValueError)


HUGE_INT = "1" + "0" * 400
LONG_STR = '"' + "x" * 1000 + '"'


@pytest.mark.parametrize("raw,shown", [
    ("0", "0"), ("-1", "-1"), ("-0.0", "-0.0"), ("1e-400", "0.0"),
    ('"0.001"', '"0.001"'), ("true", "true"), ("false", "false"),
    ("NaN", "NaN"), ("Infinity", "Infinity"), ("-Infinity", "-Infinity"),
    ("[]", "[]"), ("{}", "{}"),
    (HUGE_INT, HUGE_INT[:80]), (LONG_STR, LONG_STR[:80]),
], ids=["zero", "negative", "negative-zero", "underflow", "string", "true", "false",
        "nan", "infinity", "negative-infinity", "array", "object", "huge-int", "long-string"])
def test_mincontract_not_a_positive_finite_number_is_rejected(tmp_path, raw, shown):
    bad = tmp_path / "bad.json"
    bad.write_text(json.dumps(FOUR)[:-1] + ', "mincontract": ' + raw + "}")
    lib = FakeLib(SETTERS)
    with pytest.raises(run_json.SyminfoError) as e:
        run_json.apply_syminfo(lib, ST, bad)
    assert str(e.value) == BAD_LOT + shown
    assert lib.calls == []


def test_mincontract_without_the_metadata_setter_is_rejected(tmp_path):
    lib = FakeLib(SETTERS[1:])
    with pytest.raises(run_json.SyminfoError, match="strategy_set_syminfo_metadata"):
        run_json.apply_syminfo(lib, ST, write(tmp_path, dict(FOUR, mincontract=0.25)))
    assert lib.calls == []


def test_load_strategy_declares_the_metadata_setter_signature(monkeypatch):
    monkeypatch.setattr(ctypes, "CDLL", lambda path: fake_lib())
    meta = run_json.load_strategy(Path("fake.so")).strategy_set_syminfo_metadata
    assert meta.argtypes == [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_double]
    assert meta.restype is None


# main() against the fake library.

@pytest.fixture
def harness(tmp_path, monkeypatch):
    tape = tmp_path / "tape.csv"
    tape.write_text("open,high,low,close,volume,timestamp\n"
                    "1,2,0.5,1.5,10,1000\n1.5,3,1,2.5,20,2000\n")
    native_cdll = ctypes.CDLL

    def run(lib, *extra, syminfo=None):
        argv = ["run_json.py", "--so", "fake.so", "--ohlcv", str(tape), *extra]
        if syminfo is not None:
            argv += ["--syminfo", str(write(tmp_path, syminfo, "s.json"))]
        monkeypatch.setattr(ctypes, "CDLL", lambda path, *args, **kwargs: (
            native_cdll(path, *args, **kwargs) if path is None else lib))
        monkeypatch.setattr(sys, "argv", argv)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            status = run_json.main()
        return status, out.getvalue()

    return run


def report_of(text):
    rep = json.loads(text)
    rep["elapsed_seconds"] = 0
    return rep


def count(lib, name):
    return [c[0] for c in lib.calls].count(name)


@pytest.mark.parametrize("wrapped", [False, True], ids=["flat", "wrapped"])
def test_every_text_of_the_record_reaches_the_strategy(harness, wrapped):
    # Each text that is handed over adds 1 to the reported profit of 10.
    def run(fields):
        lib = fake_lib(SETTERS + ("strategy_set_syminfo_type", "strategy_set_syminfo_string"))
        def backtest(state, *args):
            report = ctypes.cast(args[-1], ctypes.POINTER(run_json.ReportC)).contents
            report.net_profit = 10.0 + sum(
                c[0] in ("strategy_set_syminfo_type", "strategy_set_syminfo_string")
                for c in lib.calls)
        lib.run_backtest_full = backtest
        status, out = harness(lib, syminfo={"syminfo": fields} if wrapped else fields)
        assert status == 0, out
        report = json.loads(out)
        return report["summary"]["net_pnl"], report["applied_runtime"]["syminfo"]

    numbers = dict(FOUR, qty_step=0.25)
    assert run(numbers) == (10.0, {"qty_step": 0.25})
    # expectation corrected: 11 -> 12 and one text -> two, because an id names the ticker too.
    texts = {"tickerid": "X:ABC"}
    assert run({**numbers, **texts}) == (12.0, {"qty_step": 0.25, **texts, "ticker": "ABC"})
    # expectation corrected: 11 -> 17 and one text -> seven, because a script
    # reads every text of its market, not the id alone.
    texts.update(type="forex", ticker="ABC", currency="EUR", basecurrency="USD",
                 description="A/B", volumetype="base")
    assert run({**numbers, **texts}) == (17.0, {"qty_step": 0.25, **texts})


def test_unencodable_runner_text_does_not_prevent_other_overrides(tmp_path):
    lib = FakeLib(("strategy_set_syminfo_type", "strategy_set_syminfo_string"))
    request = {"type": "stock", "tickerid": "X:CATALOG", "currency": "JPY",
               "_pineforge_runner_syminfo": {
        "type": "\ud800", "strings": {"ticker": "\ud800", "currency": "EUR"}}}
    run_json.apply_syminfo(lib, ST, write(tmp_path, request))
    # expectation corrected: two calls -> five, because the record's own type and
    # currency are handed over too, and the ticker that its id names. The runner's
    # currency comes last and counts.
    assert lib.calls == [("strategy_set_syminfo_string", ST, b"tickerid", b"X:CATALOG"),
                         ("strategy_set_syminfo_string", ST, b"type", b"stock"),
                         ("strategy_set_syminfo_string", ST, b"currency", b"JPY"),
                         ("strategy_set_syminfo_string", ST, b"ticker", b"CATALOG"),
                         ("strategy_set_syminfo_string", ST, b"currency", b"EUR")]


@pytest.mark.parametrize("record,ticker", [
    # The engine reads an id the same way: tests/test_pine_ticker_id.cpp.
    ({"tickerid": "XEX:ABC"}, "ABC"),
    ({"tickerid": "ABC"}, "ABC"),
    ({"tickerid": "A:B:C"}, "B:C"),
    ({"tickerid": "XEX:"}, None),
    ({"tickerid": '={"session":"extended","symbol":"XEX:ABC"}'}, "ABC"),
    ({"tickerid": '={"type":"symbol","symbol":{"symbol" : "XEX:ABC"}}'}, "ABC"),
    ({"tickerid": r'={"symbol":"X\"E\\X:\/A\u0042C"}'}, "/ABC"),
    ({"tickerid": r'={"symbol":"\ud83d"}'}, r'"\ud83d"}'),  # no text, so the whole id counts
    ({"pro_name": "XEX:ABC"}, None),
    # A ticker of the record or of the runner counts.
    ({"tickerid": "XEX:ABC", "ticker": "DEF"}, "DEF"),
    ({"tickerid": "XEX:ABC", "_pineforge_runner_syminfo": {"strings": {"ticker": "DEF"}}}, "DEF"),
    # These three name none.
    ({"tickerid": "XEX:ABC", "ticker": ""}, "ABC"),
    ({"tickerid": "XEX:ABC", "ticker": None}, "ABC"),
    ({"tickerid": "XEX:1234", "ticker": 1234}, "1234"),
])
def test_a_record_without_a_ticker_names_it_in_its_tickerid(tmp_path, record, ticker):
    lib = FakeLib(("strategy_set_syminfo_metadata", "strategy_set_syminfo_string"))
    applied = run_json.apply_syminfo(lib, ST, write(tmp_path, record))
    named = [value.decode() for setter, _, key, value in lib.calls
             if setter == "strategy_set_syminfo_string" and key == b"ticker"]
    assert named[-1:] == ([ticker] if ticker else [])
    assert applied.get("ticker") == ticker


@pytest.mark.parametrize("doc", [dict(FOUR), dict(FOUR, mincontract=None)],
                         ids=["absent", "null"])
def test_main_without_a_grid_reports_as_without_syminfo(harness, doc):
    _, plain = harness(fake_lib())
    status, out = harness(fake_lib(), syminfo=doc)
    assert status == 0
    assert report_of(out) == report_of(plain)
    assert "syminfo" not in report_of(out)["applied_runtime"]


def test_main_records_the_grid_in_the_report_and_the_fingerprint(harness):
    _, plain = harness(fake_lib())
    status, out = harness(fake_lib(), syminfo=dict(FOUR, mincontract=0.25))
    rep = report_of(out)
    token = base64.b64decode(rep["fingerprint"]["token"])
    prov = json.loads(token)
    grid = {"qty_step": 0.25, "mincontract": 0.25}
    assert status == 0
    assert rep["applied_runtime"]["syminfo"] == grid
    assert prov["runtime"]["syminfo"] == grid
    assert rep["fingerprint"]["digest"] != report_of(plain)["fingerprint"]["digest"]
    # The digested bytes carry the grid in canonical form, and only when one was applied.
    assert b'"syminfo":{"mincontract":0.25,"qty_step":0.25}' in token
    assert b"syminfo" not in base64.b64decode(report_of(plain)["fingerprint"]["token"])


def test_main_bench_applies_the_grid_to_every_state(harness):
    lib = fake_lib()
    status, out = harness(lib, "--bench", "--warmup", "2", "--repeats", "3",
                          syminfo=dict(FOUR, mincontract=0.25))
    states = 2 + 3 + 1
    assert status == 0
    assert report_of(out)["applied_runtime"]["syminfo"] == {"qty_step": 0.25, "mincontract": 0.25}
    assert count(lib, "strategy_create") == count(lib, "strategy_free") == states
    assert [c[2] for c in lib.calls if c[0] == "strategy_set_syminfo_metadata"] \
        == [b"qty_step", b"mincontract"] * states


@pytest.mark.parametrize("extra", [
    [],
    ["--bench", "--warmup", "1", "--repeats", "1"],
    ["--bench", "--warmup", "0", "--repeats", "1"],
], ids=["body", "bench-warmup", "bench-repeats"])
def test_main_rejects_a_bad_mincontract_with_one_structured_line(harness, extra):
    lib = fake_lib()
    status, out = harness(lib, *extra, syminfo=dict(FOUR, mincontract=-1))
    assert status == 1
    assert out == ('{"engine":"pineforge","error":"' + BAD_LOT + '-1",'
                   '"code":"lot_grid_rejected","args":{}}\n')
    assert count(lib, "run_backtest_full") == 0
    assert count(lib, "strategy_create") == count(lib, "strategy_free") == 1


def test_main_with_a_grid_and_no_metadata_setter_fails(harness):
    status, out = harness(fake_lib(SETTERS[1:]), syminfo=dict(FOUR, mincontract=0.25))
    assert status == 1
    assert json.loads(out)["error"].startswith(
        "the strategy library has no strategy_set_syminfo_metadata")
    assert json.loads(out)["code"] == "strategy_library_incompatible"
    assert json.loads(out)["args"] == {"reason": "setter_missing",
                                       "missing": "strategy_set_syminfo_metadata"}


@pytest.mark.parametrize("value", [None, True], ids=["None", "True"])
def test_main_ignores_a_non_dict_from_a_replacement_apply_syminfo(harness, monkeypatch, value):
    _, plain = harness(fake_lib())
    monkeypatch.setattr(run_json, "apply_syminfo", lambda lib, strat, path: value)
    status, out = harness(fake_lib(), syminfo=dict(FOUR, mincontract=0.25))
    assert status == 0
    assert report_of(out) == report_of(plain)


# syminfo.variable_tick_size (issue #1189) is TradingView's price-banded tick table: a tick,
# then the threshold up to which it applies, ..., then the tick above the last threshold. A
# well-formed string installs the table through strategy_set_syminfo_tick_table after the
# other setters; absent or null changes nothing; each malformed form has its own message.

TABLE_SETTER = "strategy_set_syminfo_tick_table"
TABLE_SETTERS = SETTERS + (TABLE_SETTER,)
TABLE = "0.01 10 0.05 50 0.1 100 0.5 500 1 2500 5"
TABLE_CALL = (TABLE_SETTER, ST, [10.0, 50.0, 100.0, 500.0, 2500.0],
              [0.01, 0.05, 0.1, 0.5, 1.0, 5.0], 5)
BAD_TABLE = "syminfo.variable_tick_size "
BAD_COUNT = ("must hold a tick, then threshold and tick pairs (an odd count of at least 3 "
             "numbers), got ")
TABLE_REFUSAL = {"field": "price_tick_table"}


def plain_calls(lib):
    """lib.calls with the two arrays of a tick-table call read back as lists."""
    return [(c[0], c[1], list(c[2]), list(c[3]), c[4]) if c[0] == TABLE_SETTER else c
            for c in lib.calls]


@pytest.mark.parametrize("doc", [
    dict(FOUR, variable_tick_size=TABLE),
    {"syminfo": dict(FOUR, variable_tick_size=TABLE)},
    dict(FOUR, variable_tick_size="  0.01 10\t0.05 50  0.1 100 0.5 500 1 2500 5\n"),
], ids=["flat", "wrapped", "spaced"])
def test_variable_tick_size_installs_the_table_after_the_other_setters(tmp_path, doc):
    lib = FakeLib(TABLE_SETTERS)
    got = run_json.apply_syminfo(lib, ST, write(tmp_path, doc))
    assert plain_calls(lib) == FOUR_CALLS + [TABLE_CALL]
    assert all(type(v) is float for v in plain_calls(lib)[-1][2] + plain_calls(lib)[-1][3])
    assert got == {"variable_tick_size": TABLE}


def test_the_shortest_table_is_one_threshold_between_two_ticks(tmp_path):
    lib = FakeLib(TABLE_SETTERS)
    got = run_json.apply_syminfo(
        lib, ST, write(tmp_path, dict(FOUR, variable_tick_size="0.5 500 1")))
    assert plain_calls(lib) == FOUR_CALLS + [(TABLE_SETTER, ST, [500.0], [0.5, 1.0], 1)]
    assert got == {"variable_tick_size": "0.5 500 1"}


@pytest.mark.parametrize("setters", [TABLE_SETTERS, SETTERS], ids=["setter", "no-setter"])
@pytest.mark.parametrize("doc", [dict(FOUR), dict(FOUR, variable_tick_size=None)],
                         ids=["absent", "null"])
def test_variable_tick_size_absent_or_null_installs_no_table(tmp_path, doc, setters):
    lib = FakeLib(setters)
    assert run_json.apply_syminfo(lib, ST, write(tmp_path, doc)) == {}
    assert lib.calls == FOUR_CALLS


@pytest.mark.parametrize("raw,why", [
    ("5", "must be a string of numbers, got 5"),
    ("[0.5, 500, 1]", "must be a string of numbers, got [0.5, 500, 1]"),
    ("true", "must be a string of numbers, got true"),
    ('""', BAD_COUNT + "0"),
    ('"0.5"', BAD_COUNT + "1"),
    ('"0.5 500"', BAD_COUNT + "2"),
    ('"0.5 500 1 1000"', BAD_COUNT + "4"),
    ('"0.5 abc 1"', "number 2 is not a plain decimal number: abc"),
    ('"0.5 -500 1"', "number 2 is not a plain decimal number: -500"),
    ('"0.5 5e2 1"', "number 2 is not a plain decimal number: 5e2"),
    ('"nan 500 1"', "number 1 is not a plain decimal number: nan"),
    ('"0.5 ' + HUGE_INT + ' 1"', "number 2 is out of range: " + HUGE_INT[:40]),
    ('"0 500 1"', "tick 1 must be positive, got 0"),
    ('"0.5 500 0.0"', "tick 2 must be positive, got 0.0"),
    ('"0.5 0 1"', "threshold 1 must be positive, got 0"),
    ('"0.5 500 1 500 5"', "threshold 2 must be above threshold 1, got 500 after 500"),
    ('"0.5 1000 1 500 5"', "threshold 2 must be above threshold 1, got 500 after 1000"),
], ids=["number", "array", "true", "empty", "one-number", "two-numbers", "four-numbers",
        "word", "negative", "exponent", "nan", "huge", "zero-first-tick", "zero-last-tick",
        "zero-threshold", "equal-thresholds", "descending-thresholds"])
def test_a_malformed_variable_tick_size_is_refused_with_its_own_message(tmp_path, raw, why):
    bad = tmp_path / "bad.json"
    bad.write_text(json.dumps(FOUR)[:-1] + ', "variable_tick_size": ' + raw + "}")
    lib = FakeLib(TABLE_SETTERS)
    with pytest.raises(run_json.SyminfoError) as e:
        run_json.apply_syminfo(lib, ST, bad)
    assert str(e.value) == BAD_TABLE + why
    assert lib.calls == []


def test_variable_tick_size_without_the_table_setter_is_rejected(tmp_path):
    lib = FakeLib(SETTERS)
    with pytest.raises(run_json.SyminfoError, match=TABLE_SETTER):
        run_json.apply_syminfo(lib, ST, write(tmp_path, dict(FOUR, variable_tick_size=TABLE)))
    assert lib.calls == []


def test_a_table_the_engine_refuses_fails_the_run(tmp_path):
    lib = FakeLib(TABLE_SETTERS, {TABLE_SETTER: -1})
    with pytest.raises(run_json.SyminfoError) as e:
        run_json.apply_syminfo(lib, ST, write(tmp_path, dict(FOUR, variable_tick_size=TABLE)))
    assert str(e.value) == "the engine refused " + BAD_TABLE + TABLE


def test_load_strategy_declares_the_tick_table_setter_signature(monkeypatch):
    monkeypatch.setattr(ctypes, "CDLL", lambda path: fake_lib(TABLE_SETTERS))
    table = getattr(run_json.load_strategy(Path("fake.so")), TABLE_SETTER)
    assert table.argtypes == [ctypes.c_void_p, ctypes.POINTER(ctypes.c_double),
                              ctypes.POINTER(ctypes.c_double), ctypes.c_int]
    assert table.restype is ctypes.c_int


def test_main_records_the_tick_table_in_the_report_and_the_fingerprint(harness):
    _, plain = harness(fake_lib())
    status, out = harness(fake_lib(TABLE_SETTERS), syminfo=dict(FOUR, variable_tick_size=TABLE))
    rep = report_of(out)
    assert status == 0
    assert rep["applied_runtime"]["syminfo"] == {"variable_tick_size": TABLE}
    assert rep["fingerprint"]["digest"] != report_of(plain)["fingerprint"]["digest"]


def test_main_refuses_a_malformed_tick_table_with_one_structured_line(harness):
    lib = fake_lib(TABLE_SETTERS)
    status, out = harness(lib, syminfo=dict(FOUR, variable_tick_size="0.5 500"))
    assert status == 1
    assert json.loads(out) == {"engine": "pineforge", "error": BAD_TABLE + BAD_COUNT + "2",
                               "code": "symbol_metadata_rejected", "args": TABLE_REFUSAL}
    assert count(lib, "run_backtest_full") == 0


# syminfo.currency_rates lists the rates between two currencies, one entry for each pair. An
# entry goes to strategy_set_currency_rate_series after the other setters; the record names its
# numbers by their hash.

RATES_SETTER = "strategy_set_currency_rate_series"
RATES_SETTERS = SETTERS + (RATES_SETTER,)
EUR_JPY = {"from": "EUR", "to": "JPY", "times": [1000, 2000], "rates": [160, 161.5]}
USD_JPY = {"from": "USD", "to": "JPY", "times": [1500], "rates": [150.25]}


def rates_record(pair):
    numbers = b"".join(map(struct.Struct("<qd").pack, pair["times"], pair["rates"]))
    digest = hashlib.sha256(b"pineforge:account-currency-fx:i64-f64-le:v1\0" + numbers)
    return {"from": pair["from"], "to": pair["to"], "points": len(pair["times"]),
            "effective_values_sha256": digest.hexdigest()}


@pytest.mark.parametrize("wrapped", [False, True], ids=["flat", "wrapped"])
def test_currency_rates_reach_the_engine_pair_by_pair(tmp_path, wrapped):
    lib, doc = FakeLib(RATES_SETTERS), dict(FOUR, currency_rates=[EUR_JPY, USD_JPY])
    got = run_json.apply_syminfo(lib, ST, write(tmp_path, {"syminfo": doc} if wrapped else doc))
    assert lib.calls[:4] == FOUR_CALLS
    assert [call[:4] + (list(call[4]), list(call[5]), call[6]) for call in lib.calls[4:]] == [
        (RATES_SETTER, ST, b"EUR", b"JPY", [1000, 2000], [160.0, 161.5], 2),
        (RATES_SETTER, ST, b"USD", b"JPY", [1500], [150.25], 1)]
    assert got == {"currency_rates": [rates_record(EUR_JPY), rates_record(USD_JPY)]}


@pytest.mark.parametrize("setters", [RATES_SETTERS, SETTERS], ids=["setter", "no-setter"])
@pytest.mark.parametrize("doc", [dict(FOUR), dict(FOUR, currency_rates=None), dict(FOUR, currency_rates=[])],
                         ids=["absent", "null", "empty"])
def test_without_a_pair_nothing_is_installed(tmp_path, doc, setters):
    lib = FakeLib(setters)
    assert run_json.apply_syminfo(lib, ST, write(tmp_path, doc)) == {}
    assert lib.calls == FOUR_CALLS


@pytest.mark.parametrize("raw", [
    json.dumps(EUR_JPY),
    "[1]",
    '[{"from": "EUR", "to": "JPY", "times": [1000]}]',
    '[{"from": 1, "to": "JPY", "times": [1000], "rates": [160]}]',
    '[{"from": "EUR", "to": "JPY", "times": 1000, "rates": [160]}]',
    '[{"from": "EUR", "to": "JPY", "times": [1000, 2000], "rates": [160]}]',
    '[{"from": "EUR", "to": "JPY", "times": [1000.0], "rates": [160]}]',
    '[{"from": "EUR", "to": "JPY", "times": [9223372036854775808], "rates": [160]}]',
    '[{"from": "EUR", "to": "JPY", "times": [1000], "rates": ["160"]}]',
    '[{"from": "EUR", "to": "JPY", "times": [1000], "rates": [true]}]',
    '[{"from": "EUR", "to": "JPY", "times": [1000], "rates": [' + HUGE_INT + "]}]",
], ids=["one-pair", "number", "no-rates", "code-number", "one-time", "more-times", "fraction-time",
        "huge-time", "text-rate", "true-rate", "huge-rate"])
def test_currency_rates_of_another_form_are_refused_before_any_setter(tmp_path, raw):
    bad = tmp_path / "bad.json"
    bad.write_text(json.dumps(FOUR)[:-1] + ', "currency_rates": ' + raw + "}")
    lib = FakeLib(RATES_SETTERS)
    with pytest.raises(run_json.SyminfoError) as e:
        run_json.apply_syminfo(lib, ST, bad)
    assert str(e.value) == (
        'syminfo.currency_rates must be a list of pairs, each {"from": "EUR", "to": "JPY", '
        '"times": [unix ms, ...], "rates": [number, ...]} with one rate for each time')
    assert (e.value.code, e.value.code_args) == ("syminfo_unreadable", {"reason": "value_type"})
    assert lib.calls == []


def test_currency_rates_without_their_setter_are_refused(tmp_path):
    lib = FakeLib(SETTERS)
    with pytest.raises(run_json.SyminfoError, match=RATES_SETTER):
        run_json.apply_syminfo(lib, ST, write(tmp_path, dict(FOUR, currency_rates=[EUR_JPY])))
    assert lib.calls == []


def test_a_pair_the_engine_refuses_fails_the_run(tmp_path):
    lib = FakeLib(RATES_SETTERS, {RATES_SETTER: -1})
    with pytest.raises(run_json.SyminfoError) as e:
        run_json.apply_syminfo(lib, ST, write(tmp_path, dict(FOUR, currency_rates=[EUR_JPY])))
    assert str(e.value) == ("the engine refused syminfo.currency_rates from EUR to JPY: a pair has two "
                            "different currency codes, rising times and positive rates")
    assert (e.value.code, e.value.code_args) == ("syminfo_unreadable", {"reason": "value_type"})


def test_load_strategy_declares_the_currency_rates_setter_signature(monkeypatch):
    monkeypatch.setattr(ctypes, "CDLL", lambda path: fake_lib(RATES_SETTERS))
    setter = getattr(run_json.load_strategy(Path("fake.so")), RATES_SETTER)
    assert setter.argtypes == [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
                               ctypes.POINTER(ctypes.c_int64), ctypes.POINTER(ctypes.c_double),
                               ctypes.c_int64]
    assert setter.restype is ctypes.c_int


def test_main_records_the_currency_rates_in_the_report_and_the_fingerprint(harness):
    _, plain = harness(fake_lib())
    status, out = harness(fake_lib(RATES_SETTERS), syminfo=dict(FOUR, currency_rates=[EUR_JPY]))
    rep = report_of(out)
    assert status == 0
    assert rep["applied_runtime"]["syminfo"] == {"currency_rates": [rates_record(EUR_JPY)]}
    assert rep["fingerprint"]["digest"] != report_of(plain)["fingerprint"]["digest"]
