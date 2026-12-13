#!/usr/bin/env python3
"""TradingView's per-entry exit tapes, replayed row for row.

tests/fixtures/per_entry_exit holds independently authored synthetic
strategies on NYSE:F 15m, recorded as reference runs. Each script holds
one lot (pyramiding 2) and calls strategy.exit with no from_entry and a
relative leg (profit, loss, or both) on every bar it is held; on the first
held bar it places, once, an add of the held side that the price reaches
later: a limit through the entry price (`-lim`), a stop beyond it (`-stp`) or
a market order (`-mkt`). TradingView then covers the position entry by entry:
each entry has its own bracket at levels from its own fill price, the add's
bracket is placed at its fill and acts in the rest of that bar, each bracket
fills once, every exit fill closes the oldest open trade, and a book that goes
flat ends the brackets left. At one point of the path stop and market orders
fill before limit orders, and among them buys before sells. Every tape
directory keeps the exact Pine bytes, the export's List of Trades (UTC+8), the
run configuration (whose `bars` names the shared chart-feed rows in bars/) and
the frozen generated C++. CMake builds every tape into one module
(tests/per_entry_exit_tapes.cpp), each tape's C entry points prefixed
per_entry_exit_<tape>__.

For every tape the engine must book TradingView's trades exactly: the same
count and, row for row, the same side, quantity, entry and exit time, and
entry and exit price. The `-cf` tapes (calc_on_order_fills, which the pin did
not model) are outside the rule: known_divergences.json records where each
departs, the test requires exactly that departure, and their trades must be
the same with the rule's switch on and off.

The rule has one switch (ExitBindingRuleSwitches::global_exit_per_entry_levels).
With it off exactly 54 of the 60 tapes without calc_on_order_fills must move,
each departing from TradingView as rule_off_departures.json records. All 60 are
replayed as streams too, one stream per run of the feed between two nights (a
stream refuses a weekend or a holiday, because the lane's session names no
days), each over 1 and (in a run longer than that) 30 bars of history, and
must book the trades of a backtest over the same bars with the rule on, and
over the first run with it off too: the rule has no stream-only branch. The
calc_on_order_fills tapes must be refused by a forward stream.

usage: test_per_entry_exit_tapes.py <fixtures dir> <module> <scripts dir> [--record]
  --record rewrites rule_off_departures.json from this run instead of checking it.
"""
import csv
import ctypes
import datetime
import json
import re
import sys
from pathlib import Path

PART = "global_exit_per_entry_levels"
UNMOVED = {
    "c-l-l4-lim", "c-l-p3l4-lim", "c-s-l4-lim", "c-s-p3l4-lim",
    "d-l-p2l3-lim", "d-s-p2l3-lim",
}
STREAM_WARMUPS = (1, 30)
FORWARD_REFUSAL = "calc_on_order_fills is unsupported"
NIGHT_MS = 20 * 3600000


def tv_epoch_ms(text):
    value = datetime.datetime.fromisoformat(text).replace(tzinfo=datetime.timezone.utc)
    return int(value.timestamp() * 1000) - 8 * 3600000


def row_key(row):
    side, qty, entry_time, exit_time, entry_price, exit_price = row
    return (entry_time, exit_time, side, qty, entry_price, exit_price)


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
                     tv_epoch_ms(entry["Date and time"]), tv_epoch_ms(exit_["Date and time"]),
                     round(float(entry[price]), 6), round(float(exit_[price]), 6)])
    return sorted(rows, key=row_key)


def engine_trades(result):
    rows = [["long" if t["is_long"] else "short", round(float(t["qty"]), 8),
             int(t["entry_time"]), int(t["exit_time"]),
             round(float(t["entry_price"]), 6), round(float(t["exit_price"]), 6)]
            for t in result["trades"]]
    return sorted(rows, key=row_key)


def full_trades(result):
    return [(t["is_long"], t["qty"], t["entry_time"], t["exit_time"], t["entry_price"],
             t["exit_price"], t["pnl"]) for t in result["trades"]]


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
    their per_entry_exit_<tape>__ prefix, the library's own exports by name."""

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
    strategy_stream_push_bar per later bar, then strategy_stream_fill_report."""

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

            if lib.strategy_stream_begin(state, at(0), warm, input_tf, script_tf or input_tf) != 0:
                raise AssertionError(f"stream begin refused: {lib.strategy_get_last_error(state)}")
            for index in range(warm, n):
                if lib.strategy_stream_push_bar(state, at(index)) != 0:
                    raise AssertionError(
                        f"stream push refused at bar {index}: {lib.strategy_get_last_error(state)}")
                lib.strategy_stream_order_actions_clear(state)
            lib.strategy_stream_fill_report(state, report)

        return stream


def prefix_of(name):
    return "per_entry_exit_" + re.sub(r"[^A-Za-z0-9_]", "_", name) + "__"


def run_tape(fixtures, name, lib, strategy_class, inputs_run_kwargs, *args, **bounds):
    tape = fixtures / name
    conf = json.loads((tape / "configuration.json").read_text())
    bars, kwargs = inputs_run_kwargs(conf, tape, fixtures / conf["bars"])
    kwargs.update(bounds)
    result = strategy_class(lib, prefix_of(name), *args).run(bars, params=conf, **kwargs)
    if result.get("error"):
        raise AssertionError(f"{name}: run error {result['error']}")
    return result


def run_tapes(fixtures, names, lib, strategy_class, inputs_run_kwargs):
    outcomes, results = {}, {}
    for name in names:
        result = run_tape(fixtures, name, lib, strategy_class, inputs_run_kwargs)
        tv = tv_trades(fixtures / name / "tv_trades.csv")
        assert tv, f"{name}: empty TradingView tape"
        outcomes[name] = first_departure(tv, engine_trades(result))
        results[name] = full_trades(result)
    return outcomes, results


def set_switch(lib, on):
    state = 1 if on else 0
    assert lib.per_entry_exit_tapes_set_switch(state) == state, PART


def is_coof(fixtures, name):
    return "calc_on_order_fills=true" in (fixtures / name / "strategy.pine").read_text()


def gap_free_runs(bars_csv):
    """The feed's runs of bars between two gaps longer than a night (a weekend
    or a holiday), as (first timestamp, last timestamp, bar count). The lane's
    session string names no days, so a stream counts every day as in session
    and refuses such a gap."""
    with bars_csv.open() as f:
        stamps = [int(row["timestamp"]) for row in csv.DictReader(f)]
    runs, start = [], 0
    for index in range(1, len(stamps) + 1):
        if index == len(stamps) or stamps[index] - stamps[index - 1] > NIGHT_MS:
            runs.append((stamps[start], stamps[index - 1], index - start))
            start = index
    return runs


def stream_departures(fixtures, names, lib, batch_class, stream_class, inputs_run_kwargs):
    failures = []
    for name in names:
        conf = json.loads((fixtures / name / "configuration.json").read_text())
        runs = gap_free_runs(fixtures / conf["bars"])
        trades = 0
        for number, (first, last, count) in enumerate(runs):
            for on in ((True, False) if number == 0 else (True,)):
                set_switch(lib, on)
                try:
                    batch = run_tape(fixtures, name, lib, batch_class, inputs_run_kwargs,
                                     ohlcv_start_ms=first, ohlcv_end_ms=last)
                    for warm in (w for w in STREAM_WARMUPS if w < count):
                        streamed = run_tape(fixtures, name, lib, stream_class, inputs_run_kwargs,
                                            warm, ohlcv_start_ms=first, ohlcv_end_ms=last)
                        if full_trades(streamed) != full_trades(batch):
                            failures.append(f"{name} stream of the run from {first} ({warm} warm-up "
                                            f"bars, {PART} {'on' if on else 'off'}) books other "
                                            f"trades than the backtest")
                finally:
                    set_switch(lib, True)
                if on:
                    trades += len(batch["trades"])
        if not trades:
            failures.append(f"{name}: no trade to stream")
        print(f"  {name}: stream == backtest over {len(runs)} runs of the feed "
              f"({', '.join(str(w) for w in STREAM_WARMUPS)} warm-up bars where the run is "
              f"longer, {trades} trades; the first run with {PART} off too)")
    return failures


def forward_refusals(fixtures, names, lib, strategy_class, load_bars):
    failures = []
    for name in names:
        tape = fixtures / name
        conf = json.loads((tape / "configuration.json").read_text())
        api = strategy_class(lib, prefix_of(name)).lib
        bars, _, _ = load_bars(fixtures / conf["bars"])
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
    print(f"  {len(names)} calc_on_order_fills tapes refused by a forward stream "
          f"({FORWARD_REFUSAL})")
    return failures


def main():
    fixtures, module, scripts = (Path(a).resolve() for a in sys.argv[1:4])
    _pf_private_marker = fixtures / "README.md"
    if not _pf_private_marker.exists():
        print("SKIP private fixtures not present: tests/fixtures/per_entry_exit/README.md")
        raise SystemExit(77)
    record = "--record" in sys.argv[4:]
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
    lib.per_entry_exit_tapes_set_switch.argtypes = [ctypes.c_int]
    lib.per_entry_exit_tapes_set_switch.restype = ctypes.c_int
    lib.strategy_stream_push_bar.argtypes = [ctypes.c_void_p, ctypes.c_void_p]
    lib.strategy_stream_push_bar.restype = ctypes.c_int
    lib.strategy_stream_order_actions_clear.argtypes = [ctypes.c_void_p]

    names = (fixtures / "tapes.txt").read_text().split()
    known = json.loads((fixtures / "known_divergences.json").read_text())
    assert len(names) == len(set(names)), "tape names are unique"
    coof = [n for n in names if is_coof(fixtures, n)]
    reached = [n for n in names if n not in coof]
    assert set(known) <= set(coof), "only calc_on_order_fills tapes are known divergences"
    failures = []

    set_switch(lib, True)
    on, on_trades = run_tapes(fixtures, names, lib, TapeStrategy, inputs_run_kwargs)
    equal = 0
    for name in names:
        expected = known.get(name)
        if expected is None:
            if on[name] is None:
                equal += 1
            else:
                failures.append(f"{name}: engine departs from TradingView at {on[name]}")
        elif on[name] != {k: expected[k] for k in ("trade", "tv", "engine")}:
            failures.append(f"{name}: known divergence moved, recorded "
                            f"{ {k: expected[k] for k in ('trade', 'tv', 'engine')} }, now {on[name]}")
    rows = sum(len(tv_trades(fixtures / n / "tv_trades.csv")) for n in reached)
    print(f"per-entry exit tapes: {equal} equal to TradingView row for row, {len(known)} known "
          f"divergences ({len(coof)} calc_on_order_fills tapes, outside the rule), {len(names)} "
          f"tapes; the {len(reached)} reached-add tapes hold {rows} trades")

    failures += forward_refusals(fixtures, coof, lib, TapeStrategy, _load_bars)
    failures += stream_departures(fixtures, reached, lib, TapeStrategy, StreamStrategy,
                                  inputs_run_kwargs)

    recorded_path = fixtures / "rule_off_departures.json"
    recorded = {} if record else json.loads(recorded_path.read_text())
    expected_moved = set(reached) - UNMOVED
    for name in UNMOVED:
        recorded.pop(name, None)
    set_switch(lib, False)
    try:
        off, off_trades = run_tapes(fixtures, names, lib, TapeStrategy, inputs_run_kwargs)
    finally:
        set_switch(lib, True)
    moved = {name: off[name] for name in names if off_trades[name] != on_trades[name]}
    print(f"  {PART} off: {len(moved)} tapes move")
    if set(moved) != expected_moved:
        failures.append(f"{PART} off moves {sorted(moved)}, expected {sorted(expected_moved)}")
    for name, departure in moved.items():
        if departure is None:
            failures.append(f"{name}: equals TradingView with {PART} off")
    for name in coof:
        if off_trades[name] != on_trades[name]:
            failures.append(f"{name}: calc_on_order_fills tape moves with {PART} off")
    if not record and moved != recorded:
        failures.append(f"{PART} off: recorded {recorded}, now {moved}")
    if record:
        recorded_path.write_text(json.dumps(moved, indent=1, sort_keys=True) + "\n")
        print(f"recorded {recorded_path}")

    for failure in failures:
        print("FAIL", failure)
    return 1 if failures or equal + len(known) != len(names) else 0


if __name__ == "__main__":
    sys.exit(main())
