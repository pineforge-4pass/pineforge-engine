# PineForge tutorial — MACD on a made-up week

End-to-end backtest you can run from a fresh clone. The prices are made up, so that everybody
has the same ones and the same numbers: they show how a run works, not how a strategy would do.

```
tutorial/
├── macd/
│   ├── strategy.pine       Pine v6 reference
│   └── generated.cpp       compiled C++ (becomes strategy.so)
├── mtf/
│   ├── strategy_htf.pine   HTF SMA filter via request.security
│   ├── generated_htf.cpp   → strategy_htf.so
│   ├── strategy_ltf.pine   intra-bar via request.security_lower_tf
│   └── generated_ltf.cpp   → strategy_ltf.so
├── data/
│   ├── made_up_15m_7d.csv  672 made-up bars of 15 minutes, a week
│   ├── make_prices.py      makes them, or another week
│   └── fetch_btcusdt.py    a week of real prices from Binance's public API
├── run.py                  ctypes harness + stats
├── run_stream.py           OHLCV warmup → contiguous trade-stream replay
├── run_advanced.py         parameter sweep using ABI overrides
├── run_mtf.py              MTF demo — script_tf switch + lower_tf
├── run.sh                  one-shot: cmake build + run.py
└── CMakeLists.txt
```

Pick whichever path matches what you have installed.

## Path A — local toolchain (cmake + g++ + python3)

```bash
bash tutorial/run.sh
```

Configures CMake (first time only), builds
`tutorial/macd/strategy.so`, then runs `tutorial/run.py`. It prints:

```
MACD(12,26,9) on made_up_15m_7d.csv — 672 bars, 2026-04-29 18:15 → 2026-05-06 18:00 UTC
  trades:    49  (19W / 30L, 38.8% win)
  net pnl:   +33.51
  best/worst:+20.65 / -5.41
  max dd:    -20.76
  elapsed:   2.2 ms
```

The 49th trade is still open when the data end. It stays in the trade list, with
`open_at_end` 1; the net profit is that of the 48 closed ones.

**Which market is your file from?** [Say which market it is](https://github.com/pineforge-4pass/pineforge-release#say-which-market-it-is)
before you run a file of your own, with the image of Path B or with `pineforge-run`: this
script can't be told. The prices here are made up, for a coin that trades round the clock,
and a run takes every file for one until you say otherwise. A future's or a share's days,
weeks and months can then be wrong, and beside a second price file too early.

For a run on real prices fetch the last seven days and name the file:

```bash
python3 tutorial/data/fetch_btcusdt.py
bash tutorial/run.sh tutorial/data/btcusdt_15m_7d.csv
```

## Historical warmup → realtime trades

After `bash tutorial/run.sh` has built the MACD strategy, run:

```bash
python3 tutorial/run_stream.py
```

The script warms the strategy on the first 640 confirmed candles, converts the
remaining 32 candles into 128 ordered trade ticks, and sends that entire tail
through one `strategy_stream_push_ticks(...)` call. Positions, equity, pending
orders, Pine/TA history, and partially aggregated timeframe state remain on the
same strategy instance across the handoff.

The tutorial's prices are OHLCV rather than raw trades, so this
example expands each live candle into a deterministic OHLC trade path. Replace
that expansion with your exchange feed in production. The public API and state
lifecycle remain the same.

## Path B — Docker (no local toolchain)

Mount the strategy + OHLCV into the release hub's image,
`ghcr.io/pineforge-4pass/pineforge-release` (a released runtime plus a pinned
`pineforge-codegen`, named by its `engine<E>-codegen<C>` tag; this repository
publishes no image of its own); get a JSON report on stdout.

```bash
docker run --rm \
  -v "$(pwd)/tutorial/macd/strategy.pine:/in/strategy.pine:ro" \
  -v "$(pwd)/tutorial/data/made_up_15m_7d.csv:/in/ohlcv.csv:ro" \
  ghcr.io/pineforge-4pass/pineforge-release:latest > report.json

jq '.summary' report.json
```

The image transpiles the `.pine` with its own codegen and runs it on its own
engine, so it gives the numbers of the engine release it carries, here those of
Path A. `total_trades` in its `summary` counts closed trades,
so it says 48; the 49th stands in `trades`, with `open_at_end` true.
To build the image yourself, use pineforge-release's `docker/Dockerfile`,
which vendors this tree's `docker/` harness; this repository ships no
Dockerfile. Full mount/schema reference in
[`docker/README.md`](../docker/README.md).

## Advanced — re-run with different params, no rebuild

The compiled strategy.so exports two C ABI hooks for runtime overrides:

| Hook                        | Overrides                                  |
| --------------------------- | ------------------------------------------ |
| `strategy_set_input(k, v)`  | `input.*()` named values from strategy.pine (e.g. `"Fast Length"`, `"Slow Length"`, `"Signal Length"`) |
| `strategy_set_override(k, v)` | `strategy(...)` header fields (`initial_capital`, `commission_value`, `default_qty_value`, `pyramiding`, `slippage`, `default_qty_type`, `commission_type`, `process_orders_on_close`) |

### Path A — sweep grid in Python

```bash
python3 tutorial/run_advanced.py
```

Loops a small `(fast, slow)` MACD grid × two qty sizes, prints a
ranked table:

```
MACD sweep on made_up_15m_7d.csv — 672 bars, 8 configs (commission 0.04% each side)

fast slow qty  trades  win%     net_pnl      max_dd     ms
----------------------------------------------------------------
  12   26   1      49 36.7%       -5.92      -31.11    1.9
   8   21   1      55 29.1%       -9.84      -35.67    2.4
  ...
```

### Path B — overrides via env vars to the docker image

```bash
docker run --rm \
  -e PINEFORGE_INPUTS='{"Fast Length": "8", "Slow Length": "21"}' \
  -e PINEFORGE_OVERRIDES='{"default_qty_value": "5", "commission_value": "0.04"}' \
  -v "$(pwd)/tutorial/macd/strategy.pine:/in/strategy.pine:ro" \
  -v "$(pwd)/tutorial/data/made_up_15m_7d.csv:/in/ohlcv.csv:ro" \
  ghcr.io/pineforge-4pass/pineforge-release:latest \
  | jq '{applied_inputs, applied_overrides, summary}'
```

Both env vars are JSON `{key: value}` objects (values stringified).
Empty / unset → defaults from `strategy.pine`.

## Multi-timeframe (MTF) demo

Two extra `.so` files demonstrate the runtime's two MTF surfaces:

- `tutorial/mtf/strategy_htf.so` — chart at 15m, HTF SMA trend filter
  pulled in via `request.security`. Demonstrates **upward** aggregation
  (input feed → coarser TF inside the strategy).
- `tutorial/mtf/strategy_ltf.so` — chart at 1h (or any TF coarser than the
  15m feed), the feed's own 15m bars pulled in via
  `request.security_lower_tf`. Demonstrates the way **down**: the array
  holds the bars that the feed has in each chart bar. The engine makes no
  bars up. A target finer than every bar that was handed in gives an empty
  array, as on TradingView where it has no such bars.

Build and run:

```bash
cmake --build build --target strategy_tutorial_mtf_htf strategy_tutorial_mtf_ltf -j 4
python3 tutorial/run_mtf.py
```

`run_mtf.py` prints three tables, each with the exact
`run_backtest_full(...)` call signature above it:

1. **Table A** — `script_tf` sweep (`b""`, `b"15"`, `b"60"`, `b"240"`)
   over a fixed input feed. Shows how the same compiled `.so` reinterprets
   cadence per run.
2. **Table B** — `(input_tf, script_tf)` pair matrix. Shows the
   auto-detect → defaulting → concatenation chain on resolved
   `input_tf_seconds` / `script_tf_seconds` / `script_tf_ratio`.
3. **Table C** — the 15m bars of `request.security_lower_tf` on two charts
   (`b"60"` → 4 per whole chart bar; `b"240"` → 16 per whole chart bar).
   `security_feeds_total` counts them all.

Full design notes (validation rules, codegen contract, how to hand finer
bars in) live in
[docs/pages/mtf.md](../docs/pages/mtf.md).

## Modify the strategy

`generated.cpp` is plain C++ over the Pine source host
(`<pineforge/source/pine_strategy_host.hpp>`, on top of `<pineforge/engine.hpp>`). Edit it
(swap `ta::MACD` for `ta::RSI`, change params, add an exit rule),
then rerun whichever path you used. `strategy.pine` is the PineScript
form the C++ mirrors.

Real prices: `python3 tutorial/data/fetch_btcusdt.py`
(supports `--symbol`, `--interval`, `--limit`), then name the file that it writes, as above.
Another made-up week: `python3 tutorial/data/make_prices.py --seed 7 -o my.csv`.

Opt out of the tutorial build: `cmake -B build -DPINEFORGE_BUILD_TUTORIAL=OFF`.
