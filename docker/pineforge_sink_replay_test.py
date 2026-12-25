"""Red-first parser tests for the proposed pf-report-replay/v1 companion."""
from __future__ import annotations

import hashlib
import io
import json

import pytest

import pf_sink
from run_json import write_report_sinks


def _wire(value, *, allow_nan=False):
    return (
        json.dumps(
            value,
            ensure_ascii=False,
            separators=(",", ":"),
            allow_nan=allow_nan,
        ).encode("utf-8")
        + b"\n"
    )


_S_HEADER = {
    "schema": "pf-report-replay",
    "version": 1,
    "run_id": "replay",
    "engine": "pineforge",
    "records": [{
        "type": "S",
        "fields": ["initial_capital", "pointvalue", "net_profit_sum"],
        "types": ["f64", "f64", "f64"],
        "units": ["account_ccy", "quote_ccy", "account_ccy"],
    }],
}


def _companion(rows=(), *, counts=None, base_sha256=None, extra=b""):
    body = _wire(_S_HEADER)
    for row in rows:
        body += _wire(row, allow_nan=True)
    if counts is None:
        counts = {"S": sum(row[0] == "S" for row in rows)}
    trailer = {
        "trailer": "pf-report-replay",
        "version": 1,
        "counts": counts,
        "sha256": hashlib.sha256(body).hexdigest(),
    }
    if base_sha256 is not None:
        trailer["base_sha256"] = base_sha256
    return body + _wire(trailer) + extra


def _read(data):
    reader = pf_sink.ReplaySinkReader(stream=io.BytesIO(data))
    return list(reader), reader


def test_bound_replay_uses_signed_totals_at_every_close(tmp_path):
    # The last unit rounds away in gains. A running net would keep it.
    large = float(1 << 53)
    primary, companion = tmp_path / "primary", tmp_path / "companion"
    trades, replay = [], []
    for i, (pnl, net) in enumerate(((large, large), (-large, 0.0), (1.0, 0.0))):
        trades.append(["T", i + 1, "long", i, i + 1, 1.0, 2.0, 1.0, pnl,
                       0.0, 0.0, 0.0, 0.0, i, i + 1, False, i + 1, 1, "in", "out", "", 0.0])
        trades.append(["E", i + 1, 1000.0 + net, 0.0])
        replay.append(["R", i + 1, i] + [None] * 13)
        replay.append(["Q", i, i + 1, i + 1, net, "kernel_open", 0.0, 0.0])
    write_report_sinks(primary_path=primary, replay_path=companion, run_id="signed",
                       initial_capital=1000.0, pointvalue=1.0, net_profit_sum=0.0,
                       primary_records=trades, replay_records=replay)
    with pf_sink.ReplaySinkReader(companion, primary_path=primary) as reader:
        points = [row.as_dict()["net_profit_sum"] for row in reader if row.tag == "Q"]
        assert reader.complete and points == [large, 0.0, 0.0]


def test_bound_replay_uses_final_slices_at_physical_cutoffs(tmp_path):
    # Two physical closes. The first is split into two equal pieces;
    # rounding each piece gives 1.0 instead of half the original profit.
    primary, companion = tmp_path / "primary", tmp_path / "companion"
    whole = 2.0000000002
    rows = []
    replay = []
    for i, (sid, child, transaction) in enumerate(((0, 1, 1.0), (0, 0, 2.0), (1, 0, 2.0))):
        pnl = 1.0 if sid == 0 else -1.0
        rows.append(["T", i + 1, "long", 0, 1, 1.0, 1.0 + pnl, 1.0, pnl, pnl * 100.0,
                     0.0, 0.0, 0.0, 0, 1, False, sid + 1, 1, "in", "out", "", 0.0])
        replay.append(["R", i + 1, sid, "1", i, 3, pf_sink.REPLAY_RECUT_FIELDS, child,
                       transaction, 2.0 if sid == 0 else 1.0, whole if sid == 0 else -1.0,
                       0.0, 0.0, 0.0, None, None])
    rows.extend([["E", 1, 1002.0, 0.0], ["E", 2, 1001.0, 0.0]])
    replay.extend([["Q", 0, 1, 1, 2.0, "kernel_open", 0.0, 0.0],
                   ["Q", 1, 2, 2, 1.0, "kernel_open", 0.0, 0.0]])

    def validate(total):
        write_report_sinks(primary_path=primary, replay_path=companion, run_id="split",
                           initial_capital=1000.0, pointvalue=1.0, net_profit_sum=total,
                           primary_records=rows, replay_records=replay)
        with pf_sink.ReplaySinkReader(companion, primary_path=primary) as reader:
            list(reader)
            assert reader.complete

    validate(1.0)
    with pytest.raises(pf_sink.ReplaySinkFormatError) as caught:
        validate(whole - 1.0)
    assert caught.value.code_args["reason"] == "replay_mismatch"


def test_reordered_closes_use_list_order_within_the_settlement_cutoff(tmp_path):
    # In settlement order, large + 1 + 1 rounds back to large. In the
    # final list the small gains combine before the large one.
    large = float(1 << 53)
    primary, companion = tmp_path / "primary", tmp_path / "companion"
    rows, replay = [], []
    for i, (sid, pnl) in enumerate(((2, 1.0), (1, 1.0), (0, large))):
        rows.append(["T", i + 1, "long", 0, 1, 1.0, 1.0 + pnl, 1.0, pnl, pnl * 100.0,
                     0.0, 0.0, 0.0, 0, 1, False, sid + 1, 1, "in", "out", "", 0.0])
        replay.append(["R", i + 1, sid, "1", i, 3, [], sid,
                       1.0, 1.0, pnl, 0.0, 0.0, 0.0, None, None])
    for index, net in enumerate((large, large, large + 2.0)):
        rows.append(["E", index, 1000.0 + net, 0.0])
        replay.append(["Q", index, index, index + 1, net, "kernel_open", 0.0, 0.0])
    write_report_sinks(primary_path=primary, replay_path=companion, run_id="reordered",
                       initial_capital=1000.0, pointvalue=1.0, net_profit_sum=large + 2.0,
                       primary_records=rows, replay_records=replay)
    with pf_sink.ReplaySinkReader(companion, primary_path=primary) as reader:
        list(reader)
        assert reader.complete


def _after_closes(tmp_path, capital, profits, points, net=None, final=None):
    """A trade for each profit, then points of these: basis, equity, term and open fees."""
    primary, companion = tmp_path / "primary", tmp_path / "companion"
    rows, replay = [], []
    if net is None:
        net = sum(profits)
    for i, pnl in enumerate(profits):
        rows.append(["T", i + 1, "long", i, i + 1, 1.0, 1.0 + pnl, 1.0, pnl, 0.0,
                     0.0, 0.0, 0.0, i, i + 1, False, i + 1, 1, "in", "out", "", 0.0])
        replay.append(["R", i + 1, i] + [None] * 13)
    for i, (basis, equity, term, fees) in enumerate(points):
        rows.append(["E", i, equity, 0.0])
        replay.append(["Q", i, i, len(profits), net, basis, term, fees])
    write_report_sinks(primary_path=primary, replay_path=companion, run_id="fees",
                       initial_capital=capital, pointvalue=1.0,
                       net_profit_sum=net if final is None else final,
                       primary_records=rows, replay_records=replay)
    return primary, companion


def test_the_losses_hold_what_the_open_lots_have_paid(tmp_path):
    # The loss and the fee come off the gains as one number, 2. One after the other they
    # would round away. The point of a terminal quote is added up the same way.
    large = float(1 << 54)
    primary, companion = _after_closes(tmp_path, 4.0, [large, -1.0], [
        ("kernel_open", large, 0.0, 1.0), ("terminal_quote", large, 0.0, 1.0)])
    with pf_sink.ReplaySinkReader(companion, primary_path=primary) as reader:
        list(reader)
        assert reader.complete


def test_a_run_adds_up_its_closed_trades_the_same_way_throughout(tmp_path):
    # Gains less losses, or one sum of all: here they end in different last digits.
    split, whole = (0.1 + 0.2) - 0.3, (0.1 - 0.3) + 0.2
    assert split != whole

    def validate(net, final):
        primary, companion = _after_closes(tmp_path, 1000.0, [0.1, -0.3, 0.2], [
            ("kernel_open", 1000.0, 0.0, 0.0)], net, final)
        with pf_sink.ReplaySinkReader(companion, primary_path=primary) as reader:
            list(reader)
            assert reader.complete

    validate(split, split)
    validate(whole, whole)
    with pytest.raises(pf_sink.ReplaySinkFormatError) as caught:
        validate(split, whole)
    assert caught.value.code_args["reason"] == "replay_mismatch"


def test_a_file_from_before_open_fee_sum_counts_it_as_zero(tmp_path):
    # It took the fees off the term. At a terminal quote the term held the net profit too.
    primary, companion = _after_closes(tmp_path, 1000.0, [4.0], [
        ("kernel_open", 1005.0, 1.0, 0.0), ("terminal_quote", 1005.0, 5.0, 0.0)])
    *lines, trailer = map(json.loads, companion.read_bytes().splitlines())
    for key in ("fields", "types", "units"):
        lines[0]["records"][1][key].pop()
    for row in lines[1:]:
        if row[0] == "Q":
            row.pop()
    body = b"".join(map(_wire, lines))
    trailer["sha256"] = hashlib.sha256(body).hexdigest()
    companion.write_bytes(body + _wire(trailer))
    with pf_sink.ReplaySinkReader(companion, primary_path=primary) as reader:
        fees = [row.as_dict()["open_fee_sum"] for row in reader if row.tag == "Q"]
        assert reader.complete and fees == [0.0, 0.0]


@pytest.mark.parametrize(
    "values",
    [(5_000.0, 2.5, 17.0), (12_345.0, 0.25, -6.0),
     (5_000.0, None, 17.0), (None, 2.5, 17.0), (5_000.0, 2.5, None)],  # moved: an overflow carries on and prints absent
    ids=["positive-profit", "negative-profit", "null", "absent-capital", "absent-profit"],
)
def test_companion_has_exactly_one_s_record_and_its_own_receipt(values):
    records, reader = _read(_companion(
        [["S", *values]],
        base_sha256="a" * 64,
    ))

    assert reader.complete
    assert reader.counts == {"S": 1}
    assert [record.tag for record in records] == ["S"]
    assert records[0].fields == (
        "initial_capital", "pointvalue", "net_profit_sum"
    )
    assert records[0].values == values
    assert reader.trailer["base_sha256"] == "a" * 64
    assert reader.trailer["sha256"] == reader.sha256


@pytest.mark.parametrize(
    "row",
    [
        ["S", 5_000.0, 2.5],
        ["S", 5_000.0, 2.5, 17.0, 99.0],
        ["S", "5000.0", 2.5, 17.0],
        ["S", True, 2.5, 17.0],
        ["S", 5_000.0, float("nan"), 17.0],
        ["S", 5_000.0, float("inf"), 17.0],
    ],
    ids=[
        "short",
        "long",
        "string",
        "boolean",
        "nan",
        "infinity",
    ],
)
def test_malformed_s_record_is_a_typed_companion_error(row):
    with pytest.raises(pf_sink.ReplaySinkFormatError) as caught:
        _read(_companion([row]))

    assert caught.value.code == "s_record_invalid"


def test_missing_s_record_is_rejected_even_with_a_valid_hash_and_trailer():
    with pytest.raises(pf_sink.ReplaySinkFormatError) as caught:
        _read(_companion([]))

    assert caught.value.code == "missing_s"


def test_duplicate_s_records_are_rejected():
    with pytest.raises(pf_sink.ReplaySinkFormatError) as caught:
        _read(_companion([
            ["S", 5_000.0, 2.5, 17.0],
            ["S", 5_000.0, 2.5, 17.0],
        ]))

    assert caught.value.code == "duplicate_s"


def test_trailer_must_follow_s_and_eof_must_follow_the_trailer():
    body = _wire(_S_HEADER)
    trailer = {
        "trailer": "pf-report-replay",
        "version": 1,
        "counts": {"S": 0},
        "sha256": hashlib.sha256(body).hexdigest(),
    }
    with pytest.raises(pf_sink.ReplaySinkFormatError) as caught:
        _read(body + _wire(trailer) + _wire(["S", 5_000.0, 2.5, 17.0]))
    assert caught.value.code == "trailer_out_of_order"

    with pytest.raises(pf_sink.ReplaySinkFormatError) as caught:
        _read(_companion(
            [["S", 5_000.0, 2.5, 17.0]],
            extra=b'{"after":"eof"}\n',
        ))
    assert caught.value.code == "trailing_bytes"


def test_existing_v1_reader_rejects_an_injected_s_record(tmp_path):
    primary_header = {
        "schema": "pf-report-sink",
        "version": 1,
        "run_id": "replay",
        "engine": "pineforge",
        "records": [
            {
                "type": "E",
                "fields": ["time_ms", "equity", "open_profit"],
                "types": ["i64", "f64?", "f64?"],
                "units": ["unix_ms", "account_ccy", "account_ccy"],
            },
            {
                "type": "T",
                "fields": [
                    "n", "side", "entry_time", "exit_time", "entry_price",
                    "exit_price", "qty", "pnl", "pnl_pct", "max_runup",
                    "max_drawdown", "commission", "entry_bar_index",
                    "exit_bar_index", "open_at_end", "entry_incarnation",
                    "close_cause", "entry_id", "exit_id", "exit_comment", "entry_commission",
                ],
                "types": [
                    "i64", "str", "i64", "i64", "f64?", "f64?", "f64?",
                    "f64?", "f64?", "f64?", "f64?", "f64?", "i64", "i64",
                    "bool", "u64", "i64", "str", "str", "str", "f64?",
                ],
                "units": [
                    "", "", "unix_ms", "unix_ms", "quote_ccy", "quote_ccy",
                    "qty", "account_ccy", "percent", "account_ccy",
                    "account_ccy", "account_ccy", "script_bar", "script_bar",
                    "", "", "", "", "", "", "account_ccy",
                ],
            },
        ],
    }
    path = tmp_path / "replay-primary-with-injected-s.jsonl"
    path.write_bytes(
        _wire(primary_header)
        + _wire(["S", 5_000.0, 2.5, 17.0])
    )
    with pytest.raises(pf_sink.SinkFormatError):
        with pf_sink.SinkReader(path) as reader:
            list(reader)
