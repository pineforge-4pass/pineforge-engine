# Trading metrics reference {#metrics}

@tableofcontents

Every backtest report (`pf_report_t::metrics`, ABI v2) carries a computed
trading-metrics suite plus the raw per-script-bar equity curve. This page is
the complete metric list with definitions, units, NaN rules, and validation
status. The per-field doxygen in `<pineforge/pineforge.h>` is the canonical
contract; this page is the readable index of it.

@see @ref report_schema for where the blocks sit inside `pf_report_t`.

## Blocks

| Block | Type | Scope |
| --- | --- | --- |
| `metrics.all` | #pf_trade_stats_t | All closed trades |
| `metrics.longs` | #pf_trade_stats_t | Long trades only |
| `metrics.shorts` | #pf_trade_stats_t | Short trades only |
| `metrics.equity` | #pf_equity_stats_t | Equity-curve stats (all-trades only, like TradingView) |
| `equity_curve[]` | #pf_equity_point_t | One point per script bar: `{time_ms, equity, open_profit}` |

## Trade statistics (per block: All / Long / Short)

Conventions: loss-side currency fields are **positive magnitudes**; percent
fields are on the 0–100 scale; per-trade `%` derives from
`pf_trade_t::pnl_pct` = **net return-on-cost** (`net pnl / (entry_price ×
qty × pointvalue × fx + entry fee) × 100`, TradingView-arbitrated; the exit
fee reduces the pnl only). With `NativeRunSpec::ten_digit_money`, and in every
Pine strategy, the difference of the trade's values at its two prices less both
fees stands in place of `net pnl`, which can end in another last digit.

| Field | Definition | Undefined → NaN when |
| --- | --- | --- |
| `num_trades` | Closed trades in the block | — |
| `num_wins` / `num_losses` | Trades with `pnl > 0` / `pnl < 0` | — |
| `num_even` | Trades with `pnl == 0.0` exactly; break both streaks, excluded from win/loss averages | — |
| `percent_profitable` | `100 · num_wins / num_trades` | no trades |
| `net_profit` | Σ pnl (account currency, net of commission), added up trade by trade; with `NativeRunSpec::ten_digit_money`, and in every Pine strategy, `gross_profit − gross_loss`, which can differ in the last digit | — |
| `net_profit_pct` | `net_profit / initial_capital · 100` | capital ≤ 0 |
| `gross_profit` (+`_pct`) | Σ winning pnl; pct of initial capital | capital <= 0 (pct) |
| `gross_loss` (+`_pct`) | Σ \|losing pnl\|, a positive magnitude; pct of initial capital | capital <= 0 (pct) |
| `profit_factor` | `gross_profit / gross_loss` | zero gross loss |
| `avg_trade` (+`_pct`) | `net_profit / num_trades`; pct = mean `pnl_pct` | no trades |
| `avg_win` (+`_pct`) | `gross_profit / num_wins`; pct = mean `pnl_pct` of trades that made money | no wins |
| `avg_loss` (+`_pct`) | `gross_loss / num_losses`; pct = minus the mean `pnl_pct` of trades that lost money, which can give a negative average at negative cost | no losses |
| `ratio_avg_win_avg_loss` | `avg_win / avg_loss` | either side empty, or no positive average loss |
| `largest_win` (+`_pct`) | Largest gain in money; `_pct` = largest positive `pnl_pct` among all closed trades in the block | no money gain; for `_pct`, no positive return |
| `largest_loss` (+`_pct`) | Largest loss in money; `_pct` = magnitude of the most negative `pnl_pct` among all closed trades in the block | no money loss; for `_pct`, no negative return |
| `commission_paid` | Σ `pf_trade_t::commission` (captured at close from actual deductions) | — |
| `expectancy` | `(num_wins/n)·avg_win − (num_losses/n)·avg_loss`, currency per trade | no trades |
| `max_consecutive_wins` / `_losses` | Longest run; even trades reset both | — |
| `avg_bars_in_trade` / `_wins` / `_losses` | Mean of `exit_bar − entry_bar + 1` in script bars, **including** the entry bar | empty set |

A native host can ask for the rows of a position it still holds at the end
(`report_open_position_at_end`). They count like closed trades in every figure
above, with an estimated exit fee.

A converted Pine script is counted the way TradingView does it. A position
still held at the end stays in the trade list and out of the counts. The entry
fees its lots have paid are taken off `net_profit` and are part of `gross_loss`,
so of `avg_loss` too, and of `commission_paid`. An empty group shows 0 average
bars, and with losses but no wins `ratio_avg_win_avg_loss` is 0.

A trade of a converted script that closes at a price of exactly 0, long or short,
has a `pnl` and a `pnl_pct` of 0 in the report. It counts in `num_trades`, in
`num_even` and in the averages over all trades. What it has really made is in none
of the figures above, but `pf_report_t::net_profit`, the equity and all that the
script reads keep it. With `--report-replay` the trades and the figures show it too,
because whoever reads that file adds the trades up to the money of the account.

A trade can lose more than a double holds, for example with a fee of 1e308 at the entry
and at the exit. It has no value for its profit and its return, and no sum of money with
it has one. With `NativeRunSpec::ten_digit_money`, and in every Pine strategy, the
average returns have one all the same, in `all`, `longs` and `shorts` alike: the trade
counts and adds nothing, and the largest returns pass it over (recorded). Four trades,
three of them at -200 % and one without a return, have an average of -150 %.

Native settlement converts each percentage fee at the account rate of the
fill that pays it. Each lot closed or opened takes its own
share of the execution fee by units. The opening lot keeps that share even when FX
changes. A partial close takes its part of it, and the surviving units keep the rest.
With `NativeRunSpec::ten_digit_money`, and in every Pine strategy, each of these parts
counts from the fee and the quantity at the opening, in ten significant digits.
Each point of the equity
curve converts at the rate of the bar's close, which has the time of the next
chart open: a curve change within a chart bar counts there already. With
`NativeRunSpec::account_fx_at_bar_open`, and in every Pine strategy, it first
counts at the next chart open, including on magnified runs. Native
confirmed-bar streams use the same rule.

## Equity statistics (`metrics.equity`, all-trades only)

The equity curve samples `initial_capital + net_profit + open_profit` at
every **script-bar close**, timestamped with the script-bar **open** time
(also with the bar magnifier). An entry's fee counts with its close. Drawdown and
run-up are a walk over these points: what comes and goes inside a bar is in
neither, and a second walk over the curve gives the same figures. A selected
window has its own observations.

A native host can set two things differently. With `report_every_look` both are
also measured at every price the run looks at, while the curve keeps its one
point per bar. With `report_entry_fee_when_paid` an entry's fee counts when its
order fills.

| Field | Definition | Undefined → NaN when |
| --- | --- | --- |
| `max_equity_drawdown` (+`_pct`) | Peak-to-trough equity drop, positive currency; pct vs the peak in effect. In a converted script an open profit never raises the peak | — (0 when flat); peak ≤ 0 (pct) |
| `max_equity_runup` (+`_pct`) | Trough-to-peak rise, **trough resets on each new equity peak**; pct vs that trough | trough ≤ 0 (pct) |
| `buy_hold_return` (+`_pct`) | `initial_capital · (last_close/first_open − 1)`; pct of initial capital | first open or last close missing, or first open ≤ 0; capital ≤ 0 (pct) |
| `sharpe_monthly` / `sortino_monthly` | Month-end-resampled equity simple returns (chart tz, open-time bucketing), risk-free 2 %/yr (2/12 per month), annualized ×√12. Sharpe: sample (N−1) stddev. Sortino: population downside deviation vs the monthly risk-free. The pre-1.0 C spelling `sharpe_tv` / `sortino_tv` (the same `double` at the same offset) was removed for 1.0; the **serialized report key stays `sharpe_tv` / `sortino_tv`** (see @ref report_schema) | < 2 monthly returns, or zero deviation |
| `sharpe_bar` / `sortino_bar` | Same construction over per-script-bar returns, annualized by **observed bar density** (`bars/yr = (len−1)/calendar span`) — not a fixed calendar formula | < 2 returns, or zero deviation |
| `cagr` | `100 · ((final_equity/initial_capital)^(1/years) − 1)`, calendar span | span ≤ 0, or either side ≤ 0 |
| `calmar` | `cagr / max_equity_drawdown_pct` (both percent → dimensionless) | zero drawdown, or no `cagr` |
| `recovery_factor` | `net_profit / max_equity_drawdown` | zero drawdown |
| `time_in_market_pct` | `100 ·` script bars with an open position at close `/ total script bars` | empty curve |
| `open_pl` | Mark-to-market open profit at the final bar | — |

@note `cagr` takes its simple proportional form, `100 · (final_equity/initial_capital − 1) / years`,
when the measured span is under one day, and in place of the compounded value above when that value is
not finite; the report names the form used (see @ref report_schema). `calmar` divides that `cagr`, so the
report names the same form under its own key whenever `calmar` is defined.

@note Metrics are only meaningful when `strategy_get_last_error()` returns
an empty string: `run()` captures exceptions, so a failed run yields a
truncated curve and metrics over the truncated prefix.

### A converted Pine script

A converted Pine script is measured the way TradingView does it. Each script
bar's point shows equity right after its last fill at that fill's price, or at
the close if there was no fill. `open_pl` and the final equity used for CAGR
and Calmar use the closing mark even if the last bar had a fill. Run-up and
drawdown follow the execution path, also when the report omits the curve.

Closed money is starting capital plus realized gross profit less all charges
paid so far. Open profit is gross. Both bounds start at initial capital.

- **After each lot opens, closes or is cut**, use its booked price.
  `high = closed + max(open, 0)` can lower the low and
  `deep = closed + min(open, 0)` can raise the peak. Compare `high - low`
  and `peak - deep` using the updated bounds. A lot that opens without a fee
  can lower the low only with open profit.
- **At every account look**, mark any remaining position at the path price
  without slippage. Equity can lower the low only with open profit and
  raise the peak only without one. Compare `equity - low` and `peak - equity`.

The account looks after the first round at each halt, including the
first visit to a trail start. It also looks after the closing calculation
and immediate fills, then again after orders on the close when enabled.
Ordinary crossings and second rounds supply only the lot comparisons.

For example, with a charge of 1 per order, buying at 100 reduces 1000 to
999. If a waiting sale fills at the next open of 105, it leaves 1003
and the run-up is 4. Holding through a halt at 105 before selling at the
following open instead gives a run-up of 5.

Divide each rise by its ending high and multiply by 100. Keep the largest
percentage seen so far. A rise that ends at or below zero has none. A fall
sets a run-up percentage in one case: a lot lowers a low that is below zero
already. Divide that step by the low before it: from -100 to -150 it is 50%.
Divide each drop by its peak and multiply by 100; a nonpositive peak
contributes zero. Keep both percentage records separate from the largest
cash moves.

Buying and holding starts at the entry of the first trade in the report's list.
That is the first trade to close, and with `close_entries_rule = "ANY"` it need
not be the first to open. Until a trade has closed, it is the first one opened.
It buys as many whole size steps as starting capital affords, and at least one
step, even when the capital cannot pay for one. The last close counts on its
tick, as for an open position: 100.125 is 100.25 where a tick is 0.25. The move
to it is valued with the entry's point value and exchange rate; unspent cash
earns nothing. Without a fill it follows the first open, as in the table.

Starting capital divided by a price below zero is a size below zero. With
100,000 and a point worth 100, an entry at -8 comes to -125 units. Up to a last
close of 4 they lose 125 · 12 · 100 = 150,000. An entry at exactly zero has no
such size and buys one step (recorded). The count of steps has 64 bits, as for an
order's size, and a greater one comes back at the other end.

## Validation status

| Surface | Validated against | Result |
| --- | --- | --- |
| Trade statistics (counts, PF, percent bases, averages, largest-%, bars) | Real TradingView Strategy Tester export (the 2026-06-12 export of `composite-4emarsi-integration-01`, All/Long/Short panels) | Match within TV 2-dp rounding; three TV conventions arbitrated and adopted (net return-on-cost `pnl_pct`, independent largest-%, inclusive bar counts) |
| Commission + slippage economics | Historical TradingView exports: 0.1% commission + 2 ticks via `strategy_set_override` ([archived inputs](https://github.com/pineforge-4pass/pineforge-engine/blob/a03ac6d3fb42df5af1db9e39727daf450b2fb71f/validation-adhoc/4emarsi-commission-slippage-ethusdt/inputs.json)) | Historical fixed-export validation only: every fill price bit-exact and every commission row but one reproduced to the cent after the documented USDT→USD conversion. A separate historical bracket export reproduced every trade and pinned limit/stop slippage rules. These archived receipts do not claim current dynamic-FX native settlement parity; current native settlement preserves paid entry costs and allocates one execution's costs across physical effects. |
| TV risk panel (Sharpe, Sortino, drawdown/run-up rows, CAGR) | TV xlsx export (Performance + Risk-adjusted performance sheets) | Every panel value reproduced from the engine curve once TV's conventions are applied — see the definition-delta table below |
| Equity statistics (max DD ±%, Sharpe/Sortino both variants, CAGR, Calmar, recovery) | quantstats 0.0.81 + empyrical-reloaded 0.5.12 (`scripts/crossvalidate_metrics.py --all`) | At its 2026-06-12 run all 246 corpus strategies of the time ran (the corpus holds 312 now), 0 skipped, 0 mismatches; worst engine-convention \|rel Δ\| = 1.886e-11 (`pyramid-cash-fractional-commission-01`, sharpe/sortino_bar vs empyrical); 3 degenerate NaN fields (`sharpe_monthly`, zero monthly variance) agree on degeneracy across engine/numpy/empyrical/quantstats; known library-convention deltas labelled in single-strategy mode |
| Closed-form unit oracles | `tests/test_metrics_l4d.cpp` (e.g. monthly Sharpe 19/20, Sortino 114/61 exact rationals) | Within 1e-9 |

### TV risk-panel definition deltas (arbitrated 2026-06-12, all reproduced)

The engine's fields are NOT wrong where they differ from TV's panel — TV
uses different constructions. Each was reverse-engineered and reproduced
exactly from the engine curve:

| TV panel row | TV's actual construction | Engine field & difference |
| --- | --- | --- |
| Sharpe ratio | Returns of **realized** equity, account-currency: each trade counts at its exit, and a position still open at the end counts on the last bar. One return per period, from the first entry's period to the last exit's; a period with no exit gives 0. A long range uses UTC months with rf 2 %/12, a short one (77 days, for example) UTC days with rf 2 %/365. **Population** stddev, **not annualized** | `sharpe_monthly` (report key `sharpe_tv`): mark-to-market equity, always calendar months, cut in the chart's timezone. The first return runs from the end of the first month to the end of the second, so the first month gives none. rf 2 %/12, sample stddev, ×√12 |
| Sortino ratio | Same series and rf, population downside dev vs rf, not annualized | `sortino_monthly` (report key `sortino_tv`): the same months and returns as `sharpe_monthly`, population downside dev vs rf, ×√12. The two agree after dividing by √12 only when the monthly returns are the same |
| Max/avg drawdown & run-up "(close-to-close)" | Realized equity sampled at **trade exits only**, split into alternating phases at the global max/min; phase value = endpoint-to-endpoint change (durations in days corroborate) | `max_equity_drawdown/runup`: per-script-bar curve with trough-reset walk. A converted script's run-up includes open profit along the path, its drawdown open losses |
| Max DD / run-up "(intrabar)" | Settled realized curve (with entry-commission dips) vs per-trade excursion extremes | closest to a converted script's extremes, which use each lot's booked price and the position held at each account look |
| CAGR | Net over the **configured backtesting range** day count, 365-day year | `cagr`: traded calendar span, 365.25 |
| All currency rows | Converted to **account currency** at the last daily close of the quote-currency pair before the pair's running day; for a pair that trades around the clock that is the previous UTC day's close | account currency too; here it was the symbol's (USDT) |

TradingView's list of trades holds money in 32 bits. An amount beyond about 3.4e38 is
empty there (recorded); the engine writes it in full. TradingView also works out the sums of
the short trades as those of all trades less those of the long ones. Without any short trade
they can show a rest of up to a few millionths (recorded); the engine's are 0.

TradingView's report has lines that this one leaves out: the margin used (largest,
average and at the end) and what is worked out from it, the number of margin calls,
the most contracts held, the open profit in percent, the price change behind buying
and holding, outliers, how long run-ups and drawdowns last, their variants inside a
bar, and the account size required. A script reads two of them itself, as
`strategy.max_contracts_held_all` and `strategy.openprofit_percent`, and
`strategy_closed_trade_exit_comment` gives `Margin call` for each trade that a
margin call closed. The retired research scripts and overrides are preserved in
[Git history](https://github.com/pineforge-4pass/pineforge-engine/tree/a03ac6d3fb42df5af1db9e39727daf450b2fb71f/validation-adhoc/4emarsi-commission-slippage-ethusdt).

## Consuming from Python

```python
report.metrics.all.profit_factor        # ctypes mirror, see FFI page
report.metrics.equity.sharpe_monthly    # the C field name; the serialized
                                        # JSON key of this field is sharpe_tv
curve = report.equity_curve[:report.equity_curve_len]
```

Mirror classes and the mandatory `pf_abi_version()` guard: @ref ffi_python.
