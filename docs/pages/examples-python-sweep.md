# Example — Parameter sweep in Python {#examples_python_sweep}

@tableofcontents

Run a single compiled `strategy.so` over a 2-D grid of MACD periods.
**No recompile** — every iteration creates a fresh handle, sets new
inputs via the C ABI, and runs a clean backtest.

## What you'll build

```
$ python3 sweep.py
sweeping 12 combos
  fast=08 slow=21 sig=09  trades= 55  pnl=    -9.84  win=29.1%
  fast=08 slow=26 sig=09  trades= 55  pnl=    -7.60  win=30.9%
  fast=08 slow=32 sig=09  trades= 55  pnl=    -7.34  win=32.7%
  fast=08 slow=40 sig=09  trades= 51  pnl=   -12.17  win=35.3%
  fast=12 slow=21 sig=09  trades= 49  pnl=    +7.10  win=34.7%
  fast=12 slow=26 sig=09  trades= 49  pnl=    -5.92  win=36.7%   <- baseline params
  ...
12 runs in <time> ms (<time> ms/run)

top 3 by net pnl:
  (12,21, 9)  pnl=+7.10
  (12,26, 9)  pnl=-5.92
  ( 8,32, 9)  pnl=-7.34
```

These are the tutorial's made-up prices. For real ones run
`python3 tutorial/data/fetch_btcusdt.py` and name the file that it writes in `OHLCV`.

## Fresh handles keep sweeps isolated

#run_backtest resets per-run broker, trade, equity and report state before
each one-shot run. Configuration persists on the handle, and so do the
generated script's own members: the committed tutorial strategy reads its
inputs and builds its TA objects once per handle. The example
still creates a fresh handle per grid point so every configuration is explicit
and the same pattern works with workers that are processes of their own.

**Put right on 30 December 2026:** until then this said that the pattern works
safely with concurrent workers. On threads of one process it doesn't if the
script uses `timestamp`: runs can give other trades, and no error says so
([why](@ref examples_multi)). If yours does and you have swept on threads, sweep
again as below, one run behind the other: the setting that came out on top may be
a wrong one, and a better one may lie hidden among the wrong runs. **A setting
whose run had failed was counted here as well,** with the trades up to the bar on
which it stopped, and could come out on top; now the program says that it failed
and leaves it out. **If settings that differ in one input gave the same line, look at
that input's name:** one that the script hasn't got was passed over without a word,
and the script's own value ran in place of each of yours.

Do not use repeated one-shot calls to model a continuous session: use the
[streaming lifecycle](@ref streaming), which deliberately preserves the
warmed strategy and broker state across the data-source handoff.

## Source: sweep.py

Save it two directories below the repository root (for example
`demo/python/sweep.py` in a clone): the `ROOT` and `sys.path` lines assume
that depth.

The names in `inputs` are your script's own titles, letter for letter. One that it
hasn't got gives `FAILED: Fast Length = 8: unknown input key`, and a value outside
the script's limits `FAILED: Fast Length = 16: value above maximum`. Write a check
box of the script (`input.bool`) as `"true"` or `"false"`, in quotes: Python's own `True` is refused with
`invalid boolean`. The library that `tutorial/run.sh` builds can't tell any of this,
nor a wrong name in `overrides`: its three inputs are the ones below. One that the
image has compiled ([Lesson 6](@ref lesson_live)) can: name it in `SO`.

```python
#!/usr/bin/env python3
"""MACD parameter sweep — one fresh handle per backtest."""
from __future__ import annotations
import csv, ctypes, sys, time
from itertools import product
from pathlib import Path

# Reuse the ctypes mirror from tutorial/run.py.
sys.path.insert(0, str(Path(__file__).parent / "../../tutorial"))
from run import BarC, ReportC, check_abi, declare_error_code, run_error  # noqa: E402

ROOT  = Path(__file__).resolve().parent.parent.parent
SO    = ROOT / "tutorial" / "macd"  / "strategy.so"
OHLCV = ROOT / "tutorial" / "data"  / "made_up_15m_7d.csv"

def load_bars():
    with OHLCV.open(newline="") as f:
        rows = list(csv.DictReader(f))
    n = len(rows)
    bars = (BarC * n)()
    for i, r in enumerate(rows):
        bars[i] = BarC(float(r["open"]), float(r["high"]), float(r["low"]),
                       float(r["close"]), float(r["volume"]), int(r["timestamp"]))
    return bars, n

def make_lib():
    lib = ctypes.CDLL(str(SO))
    lib.strategy_create.argtypes      = [ctypes.c_char_p]
    lib.strategy_create.restype       = ctypes.c_void_p
    lib.strategy_set_input.argtypes   = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p]
    lib.strategy_set_override.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p]
    lib.run_backtest_full.argtypes    = [
        ctypes.c_void_p, ctypes.POINTER(BarC), ctypes.c_int,
        ctypes.c_char_p, ctypes.c_char_p,
        ctypes.c_int, ctypes.c_int, ctypes.c_int,
        ctypes.POINTER(ReportC)]
    lib.report_free.argtypes  = [ctypes.POINTER(ReportC)]
    lib.strategy_free.argtypes = [ctypes.c_void_p]
    lib.strategy_get_last_error.argtypes = [ctypes.c_void_p]
    lib.strategy_get_last_error.restype  = ctypes.c_char_p
    declare_error_code(lib)
    check_abi(lib)
    for name in ("strategy_set_input_checked", "strategy_set_override_checked"):
        if hasattr(lib, name):           # not in the tutorial's own library
            getattr(lib, name).argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p,
                                           ctypes.c_char_p, ctypes.c_size_t]
    return lib

def run_one(lib, bars, n, inputs: dict, overrides: dict):
    """One backtest with a freshly-allocated strategy handle: its report, and
    the reason if the run failed, else None."""
    state = lib.strategy_create(b"{}")
    why = ctypes.create_string_buffer(300)
    for name, settings in (("strategy_set_override", overrides), ("strategy_set_input", inputs)):
        for k, v in settings.items():
            if not hasattr(lib, name + "_checked"):
                getattr(lib, name)(state, k.encode(), str(v).encode())
            elif getattr(lib, name + "_checked")(state, k.encode(), str(v).encode(), why, len(why)):
                lib.strategy_free(state)   # a name that the script hasn't got, or a value outside its limits
                return ReportC(), f"{k} = {v}: {why.value.decode()}"

    report = ReportC()
    lib.run_backtest_full(state, bars, n, b"", b"", 0, 4, 3,
                          ctypes.byref(report))
    failure = run_error(lib, state)      # ask before the handle goes away
    # Caller frees the report; handle can go away now (report has its own arrays).
    lib.strategy_free(state)
    return report, failure

def main() -> int:
    if not SO.exists():
        sys.exit("strategy.so missing — run `bash tutorial/run.sh` first")

    lib = make_lib()
    bars, n = load_bars()

    overrides = {"initial_capital": 100000, "commission_value": 0.04}
    fasts, slows, signals = [8, 12, 16], [21, 26, 32, 40], [9]
    combos = [(f, sl, sg) for f, sl, sg in product(fasts, slows, signals) if f < sl]

    print(f"sweeping {len(combos)} combos")
    results, failed, t0 = [], 0, time.time()
    for fast, slow, sig in combos:
        inputs = {"Fast Length": fast, "Slow Length": slow, "Signal Length": sig}
        report, failure = run_one(lib, bars, n, inputs, overrides)
        if failure:
            failed += 1
            print(f"  fast={fast:02d} slow={slow:02d} sig={sig:02d}  FAILED: {failure}")
            lib.report_free(ctypes.byref(report))
            continue

        wins = sum(1 for i in range(report.trades_len) if report.trades[i].pnl > 0)
        win_pct = (wins / report.trades_len * 100) if report.trades_len else 0.0
        results.append((fast, slow, sig, report.trades_len, report.net_profit, win_pct))
        print(f"  fast={fast:02d} slow={slow:02d} sig={sig:02d}  "
              f"trades={report.trades_len:3d}  pnl={report.net_profit:+9.2f}  "
              f"win={win_pct:.1f}%")
        lib.report_free(ctypes.byref(report))

    elapsed = time.time() - t0
    print(f"\n{len(combos)} runs in {elapsed*1000:.1f} ms "
          f"({elapsed*1000/len(combos):.1f} ms/run)")

    print("\ntop 3 by net pnl:")
    for f, sl, sg, _, pnl, _ in sorted(results, key=lambda r: -r[4])[:3]:
        print(f"  ({f:2d},{sl:2d},{sg:2d})  pnl={pnl:+.2f}")
    if failed:
        print(f"\n{failed} of {len(combos)} runs failed and have no place here")
    return 1 if failed else 0

if __name__ == "__main__":
    sys.exit(main())
```

## Walk-forward variant

Same fresh-handle pattern, sliced bar windows. It needs a feed longer than one
window: on the tutorial's 672-bar CSV `range(0, n - window, step)` is empty and
the loop never runs. `python3 tutorial/data/make_prices.py --bars 4320 -o my_45_days.csv`
makes one up; name it in the `OHLCV` of `sweep.py`. Save the lines as a file of
their own beside `sweep.py`:

```python
import ctypes
from sweep import BarC, load_bars, make_lib, run_one

lib = make_lib()
bars, n = load_bars()
window = 30 * 24 * 4   # 30 days at 15m
step   = 7  * 24 * 4   #  7 days

for start in range(0, n - window, step):
    sub = (BarC * window)()
    ctypes.memmove(sub, ctypes.byref(bars, ctypes.sizeof(BarC) * start),
                   ctypes.sizeof(BarC) * window)

    report, failure = run_one(lib, sub, window,
                              inputs={"Fast Length": 12, "Slow Length": 26, "Signal Length": 9},
                              overrides={"initial_capital": 100000})
    print(f"window [{start:5d}..{start+window:5d}]  "
          + (f"FAILED: {failure}" if failure else f"pnl={report.net_profit:+.2f}"))
    lib.report_free(ctypes.byref(report))
```

Each window starts cold — same equity, same TA seeds, no carry-over
trades from the previous window.

## Why is this still fast?

`strategy_create` is cheap — it allocates one struct and zeros a few
buffers. The expensive work happens inside `run_backtest_full`. On the
tutorial's 672-bar feed, a fresh-handle MACD run takes ~0.5 ms — the
sweep loop's dominant cost is Python-side argument marshalling, not
the engine.

## See also

- [Tutorial: MACD](@ref tutorial_macd) — the single-run baseline
- [Lifecycle](@ref lifecycle) — one-shot reset and continuous-stream ownership
- [Configuration](@ref configuration) — every override key
- [`tutorial/run_advanced.py`](https://github.com/pineforge-4pass/pineforge-engine/blob/v2.0.2/tutorial/run_advanced.py)
  — the shipping reference implementation this example mirrors
