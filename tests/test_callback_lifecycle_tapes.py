#!/usr/bin/env python3
"""TradingView's callback and lifecycle tapes, replayed row for row.

tests/fixtures/callback_lifecycle holds independently authored synthetic
strategies, each exported by TradingView four times with identical results.
Every tape directory keeps the exact Pine bytes, the first export's List of
Trades (UTC+8), the chart-feed rows the script ran on, the run configuration
and the frozen generated C++ (codegen d9b92c7). CMake builds every tape into
one module (tests/callback_lifecycle_tapes.cpp), each tape's C entry points
prefixed callback_lifecycle_<tape>__.

For every tape the engine must book TradingView's trades exactly: the same
count and, row for row, the same side, quantity, entry and exit time, and
entry and exit price (quantities to 8 decimals: a lot-step product such as
16.032600000000002 is TradingView's 16.0326). Both sides are sorted by the
same key. PnL is not compared: TradingView's report rounds it through a
32-bit float.

known_divergences.json names the tapes whose rule this engine does not apply
yet, each with its reason and the first row where the engine departs. For
those the test requires exactly that first departure, so a change that moves
one, for better or worse, fails here until the file is updated.

The tapes the resting limit rule decides (rule_off_departures.json) are also
replayed forward: strategy_stream_begin over their first bar, as a live run
starts. Each is a calc_on_order_fills script, and a stream calculates on bar
close only, so it must refuse with its documented reason: the rule has no
forward half to depart from the backtest.

STREAMED tapes are also replayed bar by bar, as a forward run would see
them: strategy_stream_begin with a few bars of history, then
strategy_stream_push_bar for each later bar, then strategy_stream_fill_report.
The stream must book the backtest's trades field for field and TradingView's
rows, with each warm-up in STREAM_WARMUPS.

pair-hold-reissue also checks the book after the short entry, strategy.close
and the reissued long stop: it must hold the short entry's sell alone, with
the units TradingView fills for it at the next open, and no long stop with
units. That open gaps through the stop, and TradingView fills nothing else
there.

usage: test_callback_lifecycle_tapes.py <fixtures dir> <module> <scripts dir>
"""
import csv
import ctypes
import datetime
import json
import re
import sys
from pathlib import Path

# Tapes replayed as a bar-by-bar stream and the bars of history it begins with.
STREAMED = ("carried-trail-14",)
STREAM_WARMUPS = (1, 30)


def tv_epoch_ms(text, utc_plus_8):
    value = datetime.datetime.fromisoformat(text).replace(tzinfo=datetime.timezone.utc)
    return int(value.timestamp() * 1000) - (8 * 3600000 if utc_plus_8 else 0)


def tv_trades(path):
    entries, exits = {}, {}
    with path.open(encoding="utf-8-sig") as f:
        for row in csv.DictReader(f):
            number = int(row["Trade number"])
            (entries if row["Type"].startswith("Entry") else exits)[number] = row
    rows = []
    for number in sorted(exits):
        entry, exit_ = entries[number], exits[number]
        price = next(k for k in entry if k.startswith("Price"))
        rows.append([entry["Type"].split()[-1].lower(), round(float(entry["Size (qty)"]), 8),
                     tv_epoch_ms(entry["Date and time"], True),
                     tv_epoch_ms(exit_["Date and time"], True),
                     round(float(entry[price]), 6), round(float(exit_[price]), 6)])
    return sorted(rows, key=row_key)


def engine_trades(result):
    rows = [["long" if t["is_long"] else "short", round(float(t["qty"]), 8),
             int(t["entry_time"]), int(t["exit_time"]),
             round(float(t["entry_price"]), 6), round(float(t["exit_price"]), 6)]
            for t in result["trades"]]
    return sorted(rows, key=row_key)


def row_key(row):
    side, qty, entry_time, exit_time, entry_price, exit_price = row
    return (entry_time, exit_time, side, qty, entry_price, exit_price)


def first_departure(tv, engine):
    for number, (a, b) in enumerate(zip(tv, engine), start=1):
        if a != b:
            return {"trade": number, "tv": a, "engine": b}
    if len(tv) != len(engine):
        number = min(len(tv), len(engine)) + 1
        return {"trade": number,
                "tv": tv[number - 1] if len(tv) >= number else None,
                "engine": engine[number - 1] if len(engine) >= number else None}
    return None


class TapeEntryPoints:
    """One tape's view of the shared module: its own C entry points through
    their callback_lifecycle_<tape>__ prefix, the library's own exports by their names."""

    def __init__(self, lib, prefix):
        object.__setattr__(self, "_lib", lib)
        object.__setattr__(self, "_prefix", prefix)

    def __getattr__(self, name):
        try:
            return getattr(self._lib, self._prefix + name)
        except AttributeError:
            return getattr(self._lib, name)


class StreamEntryPoints(TapeEntryPoints):
    """The same entry points with the backtest replaced by a stream of the same
    bars: strategy_stream_begin with `warm` bars of history, one
    strategy_stream_push_bar per later bar, then strategy_stream_fill_report
    into the report the backtest would have filled."""

    def __init__(self, lib, prefix, warm):
        super().__init__(lib, prefix)
        object.__setattr__(self, "_warm", warm)

    def __getattr__(self, name):
        if name != "run_backtest_full":
            return super().__getattr__(name)
        lib, warm = self._lib, self._warm

        def stream(state, bars, n, input_tf, script_tf, _mag_on, _mag_samples, _mag_dist, report):
            bar_type = bars._type_
            size = ctypes.sizeof(bar_type)
            base = ctypes.addressof(bars)

            def at(index):
                return ctypes.cast(ctypes.c_void_p(base + index * size), ctypes.POINTER(bar_type))

            assert input_tf, "a stream needs the tape's input timeframe"
            if lib.strategy_stream_begin(state, at(0), warm, input_tf, script_tf or input_tf) != 0:
                raise AssertionError(f"stream begin refused: {lib.strategy_get_last_error(state)}")
            for index in range(warm, n):
                if lib.strategy_stream_push_bar(state, at(index)) != 0:
                    raise AssertionError(
                        f"stream push refused at bar {index}: {lib.strategy_get_last_error(state)}")
                lib.strategy_stream_order_actions_clear(state)
            lib.strategy_stream_fill_report(state, report)

        return stream


def full_trades(result):
    """Every trade field the stream must reproduce, in the engine's order."""
    return [(t["is_long"], t["qty"], t["entry_time"], t["exit_time"], t["entry_price"],
             t["exit_price"], t["pnl"]) for t in result["trades"]]


def stream_departures(fixtures, lib, batch_class, stream_class, inputs_run_kwargs):
    """Compare each stream with the backtest and TradingView."""
    failures = []
    for name in STREAMED:
        tape = fixtures / name
        conf = json.loads((tape / "configuration.json").read_text())
        prefix = "callback_lifecycle_" + re.sub(r"[^A-Za-z0-9_]", "_", name) + "__"
        tv = tv_trades(tape / "tv_trades.csv")
        bars, kwargs = inputs_run_kwargs(conf, tape, tape / "bars.csv")
        batch = batch_class(lib, prefix).run(bars, params=conf, **kwargs)
        batch_rows = engine_trades(batch)
        for warm in STREAM_WARMUPS:
            bars, kwargs = inputs_run_kwargs(conf, tape, tape / "bars.csv")
            streamed = stream_class(lib, prefix, warm).run(bars, params=conf, **kwargs)
            if streamed.get("error"):
                failures.append(f"{name} stream ({warm} warm-up bars): run error {streamed['error']}")
                continue
            if full_trades(streamed) != full_trades(batch):
                failures.append(f"{name} stream ({warm} warm-up bars) books other trades than the backtest")
            elif first_departure(tv, engine_trades(streamed)) is not None:
                failures.append(f"{name} stream ({warm} warm-up bars) departs from TradingView "
                                f"at {first_departure(tv, engine_trades(streamed))}")
        print(f"  {name} stream vs backtest trades including PnL; backtest trades excluding PnL "
              f"({', '.join(str(w) for w in STREAM_WARMUPS)} warm-up bars): "
              f"{'equal to' if first_departure(tv, batch_rows) is None else 'departs from'} TradingView")
    return failures


def run_tapes(fixtures, names, lib, strategy_class, inputs_run_kwargs):
    outcomes = {}
    for name in names:
        tape = fixtures / name
        conf = json.loads((tape / "configuration.json").read_text())
        bars, kwargs = inputs_run_kwargs(conf, tape, tape / "bars.csv")
        prefix = "callback_lifecycle_" + re.sub(r"[^A-Za-z0-9_]", "_", name) + "__"
        result = strategy_class(lib, prefix).run(bars, params=conf, **kwargs)
        if result.get("error"):
            raise AssertionError(f"{name}: run error {result['error']}")
        tv = tv_trades(tape / "tv_trades.csv")
        assert tv, f"{name}: empty TradingView tape"
        outcomes[name] = first_departure(tv, engine_trades(result))
    return outcomes


# Case name, reversal bar (UTC), the short entry's id, and the id the stop exits.
PAIR_HOLD = ("pair-hold-reissue", datetime.datetime(2025, 5, 14, 19, 45,
                                                    tzinfo=datetime.timezone.utc), "S", "L")


def tv_order_units(path, order_id):
    """Units TradingView fills for an entry at its entry's time: its own
    entry row and every row it closes there (the Signal is the order's id)."""
    with path.open(encoding="utf-8-sig") as f:
        rows = [row for row in csv.DictReader(f) if row["Signal"] == order_id]
    opened = next(row["Date and time"] for row in rows if row["Type"].startswith("Entry"))
    return sum(float(row["Size (qty)"]) for row in rows if row["Date and time"] == opened)


def pair_hold_barrier(fixtures, lib, strategy_class, inputs_run_kwargs):
    name, bar, short_id, from_entry = PAIR_HOLD
    tape = fixtures / name
    conf = json.loads((tape / "configuration.json").read_text())
    assert "qty_step" not in conf["runtime_overrides"], (
        f"{name}: NOT COMPARED: expected no qty_step, got {conf['runtime_overrides']['qty_step']}")
    units = tv_order_units(tape / "tv_trades.csv", short_id)
    bars, kwargs = inputs_run_kwargs(conf, tape, tape / "bars.csv")
    prefix = "callback_lifecycle_" + re.sub(r"[^A-Za-z0-9_]", "_", name) + "__"
    result = strategy_class(lib, prefix).run(
        bars, params=conf, dump_book=True,
        ohlcv_end_ms=int(bar.timestamp() * 1000), **kwargs)
    book = result.get("pending_orders", [])
    # Derived from TradingView's fills and the order machine's rules; the old
    # value (one active long stop, both flags clear) had no TradingView reading.
    # At the next open, which gaps through the stop, TradingView fills the
    # short entry for the long's units and its own and nothing else. An order
    # collected at a point trades the units it was collected with (rule 13), so
    # the book after this calculation holds that sell alone. The entry's play
    # into the book has turned it short, so the reissued exit gets no units
    # (rules 6 and 10) and strategy.close places nothing (rule 7).
    held = [(o.get("id"), o.get("qty"), o.get("stop_price"))
            for o in book if o.get("from_entry") == from_entry]
    if held:
        return f"{name}: expected no {from_entry} order with units after the reversal, got {held}"
    # No qty was written. The market transaction includes the long it closes.
    rows = [(o.get("id"), o.get("is_long"), o.get("pine_frozen_market_instruction_transaction_units"))
            for o in book]
    qty = rows[0][2] if len(rows) == 1 else None
    if (qty is None or rows[0][:2] != (short_id, 0)
            or round(float(qty), 8) != round(units, 8)):
        return (f"{name}: expected the book to hold only {short_id} selling {units} "
                f"(TradingView's fills at the next open), got {rows}")
    return None


# The rule whose tapes are replayed forward, and the reason a stream refuses them.
FORWARD_RULE = "resting_limit_tick_reach"
FORWARD_REFUSAL = "calc_on_order_fills is unsupported"


def forward_refusals(fixtures, names, lib, strategy_class, load_bars):
    failures = []
    for name in names:
        tape = fixtures / name
        if "calc_on_order_fills=true" not in (tape / "strategy.pine").read_text():
            failures.append(f"{name}: forward replay expects a calc_on_order_fills script")
            continue
        conf = json.loads((tape / "configuration.json").read_text())
        prefix = "callback_lifecycle_" + re.sub(r"[^A-Za-z0-9_]", "_", name) + "__"
        api = strategy_class(lib, prefix).lib
        bars, _, _ = load_bars(tape / "bars.csv")
        state = api.strategy_create(json.dumps(conf).encode())
        try:
            begun = api.strategy_stream_begin(state, bars, 1, conf["input_tf"].encode(),
                                              conf["script_tf"].encode())
            error = (api.strategy_get_last_error(state) or b"").decode()
        finally:
            api.strategy_free(state)
        if begun != -1 or FORWARD_REFUSAL not in error:
            failures.append(f"{name}: forward replay began ({begun}, {error!r}); "
                            f"expected the stream to refuse it ({FORWARD_REFUSAL})")
    return failures


def main():
    fixtures, module, scripts = (Path(a).resolve() for a in sys.argv[1:4])
    _pf_private_marker = fixtures / "carried-static-stop/bars.csv"
    if not _pf_private_marker.exists():
        print("SKIP private fixtures not present: tests/fixtures/callback_lifecycle/carried-static-stop/bars.csv")
        raise SystemExit(77)
    sys.path.insert(0, str(scripts))
    from run_strategy import Strategy, _check_abi, _load_bars, inputs_run_kwargs  # noqa: E402

    class TapeStrategy(Strategy):
        def __init__(self, lib, prefix):  # noqa: super().__init__ loads a path
            self.lib = TapeEntryPoints(lib, prefix)
            _check_abi(self.lib)
            self._setup_signatures()

    class StreamStrategy(Strategy):
        def __init__(self, lib, prefix, warm):  # noqa: super().__init__ loads a path
            self.lib = StreamEntryPoints(lib, prefix, warm)
            _check_abi(self.lib)
            self._setup_signatures()

    lib = ctypes.CDLL(str(module))
    lib.strategy_stream_push_bar.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    lib.strategy_stream_push_bar.restype = ctypes.c_int
    lib.strategy_stream_order_actions_clear.argtypes = [ctypes.c_void_p]

    names = (fixtures / "tapes.txt").read_text().split()
    known = json.loads((fixtures / "known_divergences.json").read_text())
    assert len(names) == len(set(names)), "tape names are unique"
    assert set(known) <= set(names), "known divergences name only tapes"
    failures = []

    departures = run_tapes(fixtures, names, lib, TapeStrategy, inputs_run_kwargs)
    equal = 0
    for name in names:
        expected = known.get(name)
        if expected is None:
            if departures[name] is None:
                equal += 1
            else:
                failures.append(f"{name}: engine departs from TradingView at {departures[name]}")
        elif departures[name] != {k: expected[k] for k in ("trade", "tv", "engine")}:
            failures.append(f"{name}: known divergence moved, recorded "
                            f"{ {k: expected[k] for k in ('trade', 'tv', 'engine')} }, now {departures[name]}")
    print(f"callback lifecycle tapes: {equal} equal to TradingView row for row, "
          f"{len(known)} known divergences, {len(names)} tapes")
    barrier = pair_hold_barrier(fixtures, lib, TapeStrategy, inputs_run_kwargs)
    if barrier:
        failures.append(barrier)
    else:
        print("  pair-hold-reissue: the book holds the reversal's sell alone; the reissued stop has no units")
    failures.extend(stream_departures(fixtures, lib, TapeStrategy, StreamStrategy, inputs_run_kwargs))

    recorded_path = fixtures / "rule_off_departures.json"
    recorded = json.loads(recorded_path.read_text())
    forward = sorted(recorded.get(FORWARD_RULE, {}))
    refused = forward_refusals(fixtures, forward, lib, TapeStrategy, _load_bars)
    failures += refused
    if forward and not refused:
        print(f"  {FORWARD_RULE}: {len(forward)} tapes replayed forward, each refused by the "
              f"stream ({FORWARD_REFUSAL})")
    elif not forward:
        failures.append(f"{FORWARD_RULE}: no tape to replay forward")

    for failure in failures:
        print("FAIL", failure)
    return 1 if failures or equal + len(known) != len(names) else 0


if __name__ == "__main__":
    sys.exit(main())
