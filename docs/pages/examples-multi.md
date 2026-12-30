# Example — Multi-strategy harness {#examples_multi}

@tableofcontents

Load N different compiled strategies, run them in parallel against the
same OHLCV feed, and rank by net PnL.

**Put right on 30 December 2026.** Until then this page ran the strategies on
threads of one process and said that they never collide. They can: **two
different compiled strategies that run at the same time in one process can give
other trades than each of them alone, or never come back, and no error says
so.** With this page's old program and a market of its own for each strategy,
158 of 768 runs had other trades in our test of 2.0.2; with the new program
none, and it took a ninth of the time. If you have used this page as it was, run
each strategy once alone and hold its trades against those that you have.

The PineForge ABI is **pure C**, and each `.so` keeps its internals to itself.
So different strategies, even compiled at different runtime versions, can be
loaded into one process and run there **one behind the other**. At the same
time each run needs **a process of its own**: the time zone belongs to the whole
process, and two runs that go on at once can pull it away from each other.

## What you'll build

```
$ python3 multi.py strategies/*.so
loaded 12 strategies, 672 bars
running 12 backtests across 8 workers...
  [ ✓] macd_cross                trades= 49  pnl=   +33.51  1.2 ms
  [ ✓] rsi_meanreversion         trades= 87  pnl=   +21.30  2.1 ms
  [ ✓] supertrend                trades= 23  pnl=   +84.55  0.9 ms
  [ ✓] bbands_squeeze            trades= 14  pnl=   -18.00  0.7 ms
  ...
ranking:
   1. supertrend                pnl=  +84.55  trades=23
   2. ema_ribbon                pnl=  +45.20  trades=31
   3. macd_cross                pnl=  +33.51  trades=49
   ...
```

The `macd_cross` row is the tutorial MACD on the tutorial feed; the other rows
are illustrative, standing in for your own strategies.

## Why this works

- **Hidden visibility** — each `.so` exports only its `PF_API` C symbols,
  one toolchain symbol, `std::piecewise_construct`, and on Linux a weak
  `operator new` (the inventory is on
  [ABI stability](@ref abi_stability)). Internal C++
  classes (`BacktestEngine`, `ta::*`) stay hidden. No symbol clashes between
  strategies.
- **A process for each worker** — every strategy handle owns its own bar
  loop, TA buffers, security caches. What handles share is their process, its
  time zone above all. In a process of its own a run meets no other.
- **One runtime per `.so`** — each `.so` carries its own copy of the
  runtime, so `.so` files built against different engine releases load side
  by side. `pf_report_t` grows with the ABI (4 in v1.0.0, 3 in v0.13.1), so
  check each one's `pf_abi_version()` before handing it the `ReportC` below
  (see [ABI stability](@ref abi_stability)).

## Threading rule

**One handle per thread, and one run at a time per process.** A single
`pf_strategy_t` is *not* thread-safe — its internal state machine assumes
serial advance. Whatever is to run at the same time gets a process of its own.
**That holds for one strategy with other inputs, too:** if its script uses
`timestamp`, runs on several threads can give other trades, and no error says
so. In our test of 2.0.2, eight at once, it was so in 675 of 2,880 runs, and one
behind the other in none. A process of its own is the way that we have tried
without any limit.

## Source: multi.py

Save it two directories below the repository root (for example
`demo/python/multi.py` in a clone): the `ROOT` and `sys.path` lines assume that
depth.

```python
#!/usr/bin/env python3
"""Run multiple strategy.so files in parallel, a process for each worker."""
from __future__ import annotations
import csv, ctypes, sys, time
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent / "../../tutorial"))
from run import BarC, ReportC          # noqa: E402

ROOT  = Path(__file__).resolve().parent.parent.parent
OHLCV = ROOT / "tutorial" / "data" / "made_up_15m_7d.csv"
BARS, N = None, 0                      # each worker process loads its own

def load_bars():
    with OHLCV.open(newline="") as f:
        rows = list(csv.DictReader(f))
    n = len(rows)
    bars = (BarC * n)()
    for i, r in enumerate(rows):
        bars[i] = BarC(float(r["open"]), float(r["high"]), float(r["low"]),
                       float(r["close"]), float(r["volume"]), int(r["timestamp"]))
    return bars, n

def start_worker():
    """Runs once in each worker process, before its first strategy."""
    global BARS, N
    BARS, N = load_bars()

def make_lib(so_path: str):
    """Open the .so once, wire argtypes, return a ready callable bundle."""
    lib = ctypes.CDLL(so_path)
    lib.strategy_create.argtypes = [ctypes.c_char_p]
    lib.strategy_create.restype  = ctypes.c_void_p
    lib.strategy_free.argtypes   = [ctypes.c_void_p]
    lib.run_backtest_full.argtypes = [
        ctypes.c_void_p, ctypes.POINTER(BarC), ctypes.c_int,
        ctypes.c_char_p, ctypes.c_char_p,
        ctypes.c_int, ctypes.c_int, ctypes.c_int,
        ctypes.POINTER(ReportC)]
    lib.report_free.argtypes = [ctypes.POINTER(ReportC)]
    return lib

def run_one(so_path: str):
    name = Path(so_path).stem
    lib  = make_lib(so_path)

    state = lib.strategy_create(b"{}")
    report = ReportC()
    t0 = time.time()
    lib.run_backtest_full(state, BARS, N, b"", b"", 0, 4, 3,
                          ctypes.byref(report))
    elapsed_ms = (time.time() - t0) * 1000

    result = {
        "name":     name,
        "trades":   report.trades_len,
        "pnl":      report.net_profit,
        "elapsed":  elapsed_ms,
    }
    lib.report_free(ctypes.byref(report))
    lib.strategy_free(state)
    return result

def main(so_paths: list[str]) -> int:
    _, n = load_bars()
    print(f"loaded {len(so_paths)} strategies, {n} bars")
    print(f"running {len(so_paths)} backtests across 8 workers...")

    results = []
    # Processes, not threads: two runs must not go at the same time in one
    # process. A worker takes its strategies one behind the other.
    with ProcessPoolExecutor(max_workers=8, initializer=start_worker) as ex:
        futures = {ex.submit(run_one, p): p for p in so_paths}
        for f in futures:
            r = f.result()
            results.append(r)
            print(f"  [ ✓] {r['name']:25s} trades={r['trades']:3d}  "
                  f"pnl={r['pnl']:+9.2f}  {r['elapsed']:.1f} ms")

    print("\nranking:")
    for i, r in enumerate(sorted(results, key=lambda x: -x["pnl"])[:5], 1):
        print(f"  {i:2d}. {r['name']:25s} pnl={r['pnl']:+8.2f}  trades={r['trades']}")
    return 0

if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
```

## Threads or processes

Use processes, as above: `ProcessPoolExecutor` keeps one backtest running per
worker, and a worker takes its next strategy only when the last one has ended.

## See also

- [ABI stability](@ref abi_stability) — symbol isolation guarantees
- [Lifecycle](@ref lifecycle) — handle thread-safety rule

