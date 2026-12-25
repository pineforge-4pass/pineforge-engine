# Bar magnifier {#magnifier}

@tableofcontents

The bar magnifier walks smaller bars inside each chart bar. Orders can
fill along the price path of those smaller bars.

## When to enable it

Enable the magnifier when:

- Your strategy uses **intra-bar stop / limit / take-profit** orders
  whose fills depend on the OHLC path inside the parent bar.
- You're parity-checking against a TV backtest that has Bar Magnifier
  on.

Skip it when:

- Orders are **bar-close-only** (`process_orders_on_close = true`).
- You're running purely on a 1m or sub-minute feed where no extra
  resolution exists to recover.

## Enabling

```c
run_backtest_full(s, bars, n,
                  /*input_tf */ "5",
                  /*script_tf*/ "60",
                  /*bar_magnifier  */ 1,
                  /*magnifier_samples*/ 4,
                  PF_MAGNIFIER_ENDPOINTS,
                  &report);
```

| Arg | Effect |
| --- | --- |
| `bar_magnifier` | 0: off. Positive: on. Negative: not given, so the script's `use_bar_magnifier` declaration decides; without one it is off. The bar magnifier works on history only. The bars given at the stream's start run without it, so trades in them can differ from a backtest of the same script; live prices are not affected. |
| `magnifier_samples` | Changes nothing in a compiled strategy: it walks each smaller bar by its open, high, low and close. Give 4. |
| `magnifier_dist` | The same. Give `PF_MAGNIFIER_ENDPOINTS`. |

`strategy_set_magnifier_volume_weighted` can still be called and changes nothing
either.

## The intrabars a Pine strategy walks {#magnifier_intrabars}

When the input feed is finer than the script timeframe, the Pine host
uses the supplied intrabars directly or builds them from finer bars
(`tradingview_magnifier_bars` magnifier_intrabars.hpp:71). Both the chart
unit and the interval length determine the intrabar timeframe
(`tradingview_intrabar_timeframe` magnifier_intrabars.hpp:26). A `7D` chart
walks four-hour bars, while a `1W` chart walks daily bars.

| Chart | Intrabar | Buildable from 1-minute bars |
| --- | --- | --- |
| 1–14 seconds | 1 second | no |
| 15–29 seconds | 2 seconds | no |
| 30–59 seconds | 5 seconds | no |
| 1–4 minutes | 10 seconds | no — needs a 10-second feed or finer |
| 5–9 minutes | 30 seconds | no — needs a 30-second feed or finer |
| 10–14 minutes | 1 minute | yes (the feed itself) |
| 15–29 minutes | 2 minutes | yes |
| 30–59 minutes | 5 minutes | yes |
| 60–239 minutes | 10 minutes | yes |
| 240–1439 minutes | 30 minutes | yes |
| 1–2 days | 1 hour | yes |
| 3 or more days | 4 hours | yes |
| Weeks or months | 1 day | yes |

On a 15-second UTC chart, a one-second feed supplies two-second bars
ending on even seconds. The chart bar owns the smaller bars that close
after its open and at or before its close. Empty intervals add no bars.

For magnified history ticks, the required input clock is the greatest common
divisor of the chart length, the intrabar length, and the offset of each
session leg's open from the intrabar grid in Unix time. A 15-minute chart
with 2-minute groups needs 1-minute input to divide the chart, even on a
continuous UTC calendar. Without the magnifier, the required clock is the
chart's own. Coverage also reports the clock of the input actually supplied.

The input clock sets the time grid. Within a magnified chart bar, a
quiet interval has no trade, even when the session is open. The magnifier
walks the available bars in order and adds no bar, price, calculation or
fill for an empty interval. History tick coverage counts only occupied
slots and their points. It still requires a feed at sufficient resolution
with increasing timestamps on the input grid. A chart interval without any
input has no bar, as in a run that calculates once a bar. Without the
magnifier single input bars may be missing, too, and early and late bars
count.

Each intrabar is the symbol's regular bar of that timeframe. Fixed intrabars count
from the session open on a 24x7 UTC symbol (00:00), NSE (09:15) and NYSE (09:30).
On `0930-1200A0900U1300-1600` they count from 09:00, with the first bar opening at 09:30. A comma starts a new count at its window's open.
On `1700-1700` they count from 17:00, also where nothing trades before 18:00: the first
4-hour cell then holds the minutes from 18:00 through 20:59. Each intrabar is cut at the session close
and belongs to the chart bar that holds its
**last traded instant**. On a 15-minute chart the 2-minute intrabar from 10:14 to 10:16
belongs to the 10:15 bar, so a chart bar's path is its own open, the intrabars
it owns (each an open, its nearer extreme, its other extreme, its close), then
its own close. Where an intrabar straddles the bar's first minute or leaves its
last one to the next bar, the chart bar's open and close are prices of their
own, which no intrabar holds. A chart open or close at the same price as the
adjacent intrabar execution shares that execution and counts once in coverage.
Equal prices in a four-point intrabar path stay separate. The rows from 1
minute to 1 day were measured against TradingView's own
`request.security_lower_tf` bars and magnified exports
(`tests/test_adapter_magnifier_intrabar_tapes.cpp`,
the private fixture set `magnifier_intrabars`).

On the measured two-leg session chart, the pairs start at each leg's open.
During the straddling pair the running high and low include prices from
both minutes. Each of an intrabar's four executions adds a quarter of its
volume to the running volume. Without intrabars each of the chart bar's own
four executions adds a quarter of the chart bar's volume. A chart open that
no intrabar holds comes before all of it and reads 0. The straddling pair
counts whole, so the running volume can pass the chart bar's own. The final
execution reports the served chart bar's high, low and volume, even when
that brings an extreme back inside its earlier range.
The adapter fills a market order placed on a pair open or extreme at that
execution's price. An order placed on a pair close or a single boundary
print fills at the next execution's price. An order placed on the final
execution fills at the next chart bar's open. That reading did not cover
continuous charts, the last bar before a break, odd-length legs or missing minutes.

The host walks the input bars themselves when it cannot build TradingView's:
an intrabar finer than the input (a 1- or 5-minute
chart on 1-minute bars), or a session it cannot resolve. A daily chart of an
exchange-listed stock is built from the minutes, but TradingView prices that
chart bar's open and close from its daily feed (the official open and close),
which a 1-minute feed does not carry. Hand the chart's own bars over with
`strategy_set_chart_bars`: each chart bar then has its own prices and volume,
and the minutes give only the path inside it. That holds for a chart of any
length. A bar handed over that has no minutes is a chart bar too and walks its
own four prices. The last bar handed over is complete even if the minutes end
inside it.

## Distribution modes

@see #pf_magnifier_distribution_t for the enum.

They place the samples of a native host's own path (`IntrabarPath::synthesized`,
in C `intrabar_samples` and `intrabar_distribution`).

| Mode | Density profile | Use case |
| --- | --- | --- |
| `PF_MAGNIFIER_UNIFORM` | Even spacing across the bar. | Symmetric noise; no prior on where fills cluster. |
| `PF_MAGNIFIER_COSINE` | Dense at the bar's two ends (cosine spacing), sparse in the middle. | Smooth volatility profile. |
| `PF_MAGNIFIER_TRIANGLE` | Linear taper from a peak. | Single-peaked intraday activity. |
| `PF_MAGNIFIER_ENDPOINTS` *(default)* | Exact O,H,L,C points + uniform fill between. | TV-parity default. Best for stop/limit fill realism. |
| `PF_MAGNIFIER_FRONT_LOADED` | Density biased toward bar open. | Open-driven assets (futures session opens). |
| `PF_MAGNIFIER_BACK_LOADED` | Density biased toward bar close. | Close-driven assets (equities rebalance). |

### Where the samples lie {#magnifier_samples}

A bar's way goes from its open to the nearer of high and low, on to the other one and to the
close. Where both are equally far, the low comes first. A run that sets `path_order` goes the way
that it names. A place on the way is told by its part *t* of the whole length, measured in price:
0 is the open, 1 the close. Of *N* samples the one with the number *i*, from 0 to *N* - 1, has
*u* = *i* / (*N* - 1) and lies at this *t*:

| Mode | *t* |
| --- | --- |
| `PF_MAGNIFIER_UNIFORM` | `u` |
| `PF_MAGNIFIER_COSINE` | `(1 - cos(pi * u)) / 2` |
| `PF_MAGNIFIER_TRIANGLE` | `sqrt(u / 2)` up to `u = 1/2`, and `1 - sqrt((1 - u) / 2)` behind it |
| `PF_MAGNIFIER_FRONT_LOADED` | `u * u` |
| `PF_MAGNIFIER_BACK_LOADED` | `1 - (1 - u) * (1 - u)` |
| `PF_MAGNIFIER_ENDPOINTS` | the corners of the way and even places between them, as below |

The first sample is the open itself and the last one the close. Fewer than two samples count as
two. On a bar that never moves every sample has its one price.

The corners are the open, the two turning points and the close. Of two at the same place, as
where a bar opens at its low, one counts. With as many samples as corners these are the samples,
and with fewer the samples lie as in `PF_MAGNIFIER_UNIFORM`. With *r* samples more than corners
they lie at the corners and at the places 1 / (*r* + 1) to *r* / (*r* + 1). Such a place that is a
corner as well (they differ by less than 1e-12) counts once. If *m* samples are left over then, they
lie at the places *k* / (*N* + 1) with *k* from *N* - *m* to *N* - 1. All of them are taken in their
order on the way.

With `volume_weighted` a bar has `samples` times its volume over the mean volume, but at least a
quarter and at most four times `samples`, rounded to a whole number, a half away from zero. Without
a volume or a mean volume it has `samples`. That number is then held between
`volume_weighted_min_samples` and `volume_weighted_max_samples`. In a run the bar's own volume
stands for the mean volume as well, so every bar has `samples`, and only these two limits can change
the number. A program that calls `sample_price_path_volume_weighted` hands in the mean volume. With
limits below two or out of order it gets two samples.

## Diagnostics

Every report carries two magnifier counters:

| Field | Meaning |
| --- | --- |
| `magnifier_sub_bars_total` | Sub-bars visited. |
| `magnifier_sample_ticks_total` | Sample ticks visited. |

The kernel's intrabar driver counts both for every run that walks an intrabar
path, so a bare C++ or C native host reports them as a compiled strategy does;
a bar that was assigned no lower-feed bars counts nothing. The Pine host
mirrors the same counts at its bar callbacks, and no state hash folds them.

Quick sanity check: expect four sample ticks per sub-bar, whatever sample
count was given. An empty
interval contributes no ticks. For example, a 10-minute chart bar with three
traded 1-minute bars has twelve sample ticks. A one-price bar that traded
nothing also counts four in a compiled strategy. In a native run it counts one,
unless the run sets `walk_still_sub_bars`.

## How it interacts with request.security()

A higher-timeframe feed brought in via `request.security()` follows the
**parent timeframe** of the security site, not the script TF. The
magnifier still runs on the script-TF parent bar; the security feed
delivers complete-bar values when the parent bar closes, partial-bar
values otherwise. See `pf_report_t::security_partial_total` to count
partial-bar evaluations.

## Reproducibility

The magnifier is **deterministic** for a given (`bars`,
`magnifier_samples`, `magnifier_dist`, `volume_weighted`) tuple. Two
runs with identical inputs produce bit-identical trade lists. There is
no internal RNG seeded from time or address.
