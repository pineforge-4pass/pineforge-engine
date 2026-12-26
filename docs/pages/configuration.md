# Configuration {#configuration}

@tableofcontents

PineForge exposes three configuration surfaces:

1. **Pine inputs** — anything declared with `input.*()` in the source script.
2. **Strategy declaration overrides** — fields of the script's `strategy(...)` call.
3. **Runtime knobs** — bar magnifier, trade-start gating, trace recording, the rate of an account in another currency.

All three are set on the **strategy handle**, before calling
#run_backtest. Calls made after a run are queued for the next run.

## Pine inputs

```c
strategy_set_input(s, "Length",          "21");
strategy_set_input(s, "Use Trend Filter","true");
strategy_set_input(s, "Source",          "close");
```

| Pine type | Serialized form |
| --- | --- |
| `int`     | decimal string, e.g. `"21"` |
| `float`   | decimal string, e.g. `"0.04"` (use `.` always — no locale) |
| `bool`    | `"true"` / `"false"` |
| `string`  | the string itself (no quoting) |
| `source`  | one of `"open"`, `"high"`, `"low"`, `"close"`, `"hl2"`, `"hlc3"`, `"ohlc4"`, `"hlcc4"` |
| `color`   | packed ARGB as a decimal integer string, e.g. `"4294901760"` for opaque red |
| `timeframe` | TV-style — `"1"`, `"5"`, `"60"`, `"1D"`, `"1W"` |

The `key` is the input's title, exactly as it appears in the Pine
`title=` argument. If no title was given, the runtime falls back to
the variable identifier.

If you leave an input unset, the script uses its default. When the script reads
a numeric or boolean override, an empty or invalid value stops the run with an
error naming the input. Use a complete number (`"12abc"` is invalid) and pass
whole decimal strings for integers (`"12.5"` is invalid). The boolean getter
also accepts `"1"` and `"0"`. With the legacy C setter, read the error after
the run with `strategy_get_last_error`. The `--inputs` and `PINEFORGE_INPUTS`
interfaces can report the error earlier when the strategy offers checked
setters, which validate inputs before execution.

@note Unknown keys are silently accepted and ignored. This lets
harnesses set a superset of inputs across multiple strategies without
per-strategy gating.

## Strategy declaration overrides

```c
strategy_set_override(s, "initial_capital",        "100000");
strategy_set_override(s, "commission_value",       "0.04");
strategy_set_override(s, "commission_type",        "percent");  /* or "cash_per_contract", "cash_per_order" */
strategy_set_override(s, "slippage",               "1");
strategy_set_override(s, "default_qty_value",      "100");
strategy_set_override(s, "default_qty_type",       "percent_of_equity"); /* or "fixed", "cash" */
strategy_set_override(s, "pyramiding",             "0");
strategy_set_override(s, "process_orders_on_close","true");
strategy_set_override(s, "close_entries_rule",     "FIFO"); /* or "ANY" */
strategy_set_override(s, "backtest_fill_limits_assumption", "1"); /* ticks past a limit order */
```

These mirror the parameters of Pine's `strategy(...)` declaration.
Setting them via the C ABI **overrides** the script-defined defaults
for this run. A Pine v6 script that omits `initial_capital`, `default_qty_type`
or `default_qty_value` runs with TradingView's Pine v6 defaults, 100000,
`percent_of_equity` and 100, which the generated constructor declares. A
hand-built `PineStrategyConfig` gets the source host's own defaults, 1000000,
`fixed` and 1.

## Runtime knobs

### Bar magnifier

Configured per-call on #run_backtest_full: 0 is off, 1 is on, and -1 follows the script's declaration.

```c
run_backtest_full(s, bars, n, "5", "60",
                  /*magnifier=*/1, /*samples=*/4,
                  PF_MAGNIFIER_ENDPOINTS, &report);
```

The sample count, its distribution and `strategy_set_magnifier_volume_weighted`
change nothing in a compiled strategy: it walks each smaller bar by its open,
high, low and close. See [Bar magnifier](@ref magnifier).

### Trace recording

```c
strategy_set_trace_enabled(s, 1);
```

Captures `// @pf-trace name=expr` pragma values per bar into
`pf_report_t::trace`. One branch per traced call when disabled. See
[Report schema § Trace records](@ref report_schema).

### Trade start gate

```c
/* Only allow strategy.entry/exit/close/order to fire on or after this bar. */
strategy_set_trade_start_time(s, 1700000000000LL);
```

Earlier bars **still execute user code** and warm TA / series state.
Only order commands are ignored. Use this to leave room for indicators
to stabilize before trades start.

**Unfilled order cap.** The run parameter `max_unfilled_orders` (default 100000; set through `NativeRunSpec::max_unfilled_orders`, in C the `pf_native_run_spec_ext_v1` field under `PF_NATIVE_SPEC_EXT_MAX_UNFILLED_ORDERS`) caps the orders open in the book that have not filled any part: placing one more stops the run with the failure code `max_unfilled_orders_exceeded`, and a run at the cap exactly goes on. A standing exit instruction counts as one as well, with or without units: an exit called again under its name and entry replaces itself, and it stops counting when it is cancelled or its lots are gone. A Pine run takes it from its strategy overrides (`StrategyOverrides::max_unfilled_orders`, the record `set_strategy_override` installs), which the adapter carries into the run spec; unset, the run keeps 100000.

### An account in another currency

A script that names no currency has its account in the chart's own: on Ether against Bitcoin
a start capital of 100000 is that many bitcoins.

If the account's currency is not the chart's, the run needs the rate of the
currency pair: what one unit of the chart's currency is worth in the account's.
Without one it counts 1 to 1 and warns of it (`account_currency_rate_missing`,
@ref report_schema).

```c
strategy_set_account_currency_fx_series(s, times_ms, rates, n);
```

The chart's currency is the one that you name for its symbol (`currency`), else USD.
The default doesn't cancel a rate: with `currency = currency.USD` in the script, the
rate counts as long as nobody names the symbol's currency. If you name it as USD, the
rate isn't used.

A point counts from the first chart bar that opens at or after its time. A
native C++ strategy decides for itself what its points mean. On TradingView:

> Take the pair's daily bar that opened last when the chart bar opened. The rate
> is the closing price of the daily bar before it. A daily bar of the pair that
> began before the run's first bar isn't there. Until a whole one is over and the
> next one has opened, the rate counts as 1 and `strategy.convert_to_account()`
> gives na.

So for a Pine script give one point for each daily bar of the pair, at the time
the **next one opens**, and only for bars that **began** at or after the run's
first bar, which is the first at or after `series_origin_ms` when that is set. The
day is the pair's own, not the chart's: the close of Friday's bar counts from
Sunday evening on. If no bar is left, give one point later than
the run: without a curve `strategy.convert_to_account()` gives its argument back.

`scripts/run_strategy.py` builds these points from the pair's daily closes. Name
the file in `inputs.json`, as
`runtime_overrides.account_currency_fx_daily_close_json`:

```json
{"timezone": "America/New_York", "trading_hours": "1700-1700",
 "closes": {"2026-01-05": 1.25, "2026-01-06": 1.26}}
```

Each date is the day on which the bar ends in that time zone, and its close
counts from the opening of the next day in the file, so leave out none of the
pair's days. A pair whose day ends at 17:00 New York should name its hours, as in
the first line above; behind its last date comes the next day from Monday to
Friday. A file with nothing but `{"2026-01-05": 1.25, "2026-01-06": 1.26}` means
days from midnight to midnight UTC on all seven days of the week, right for a pair
that trades around the clock. Ready points go into a file named as
`account_currency_fx_series_json` and reach the engine as they are. A Python host
of your own can call `daily_rate_points`.

### Rates between any two currencies

A script can ask for other rates than the chart's: `request.currency_rate()`, a
request with `currency =`, or `strategy.convert_to_account()` on a symbol in a
third currency. Hand in the rates of each pair under its two currencies, what one
unit of the first is worth in the second:

```c
strategy_set_currency_rate_series(s, "EUR", "JPY", times_ms, rates, n);
strategy_set_currency_rate_series(s, "USD", "JPY", times_ms, rates, n);
```

Everything that needs a rate reads this one list, the account's money included:
`account_currency_fx` is the short form for the pair from the chart's currency to
the account's, and is read first where both are there. The points follow the rule
above, each pair by its own days. A request with `currency =` takes the rate that
stood when the requested bar opened. A week or a month on a shorter chart takes that
rate for its open, high and low, and for its close the one that stood when its last
day opened. Inside `request.security()` the calls
`request.currency_rate()`, `strategy.convert_to_account()` and
`strategy.convert_to_symbol()` take the one from the requested bar's opening.
There TradingView differs: on requested bars of four hours or more its
`request.currency_rate()` gives, on every bar, the rate that is in force when the
whole run ends. That is a look into the future, so this engine doesn't copy it.

Let the rates begin ahead of the first requested bar, which can open a week or a
month before the chart does. A bar that opens before the first rate of its pair has
na, with a warning: with `currency =` for its prices, with the three calls for the
rate or the amount.

The bundled programs take the same pairs as one list, `currency_rates`, with the
times in Unix milliseconds:

```json
{"currency_rates": [
  {"from": "EUR", "to": "JPY", "times": [1767564000000, 1767650400000], "rates": [160, 161.5]},
  {"from": "USD", "to": "JPY", "times": [1767564000000, 1767650400000], "rates": [150.25, 151]}]}
```

For the batch runner and the Docker image it stands among the symbol's other facts,
in the file that `--syminfo` or `PINEFORGE_SYMINFO` names. The live runner reads the same
file, or takes the list itself, `--syminfo currency_rates='[...]'`.

If a pair was handed in the other way round only, the engine divides by its rate.
On TradingView the two directions are two pairs, whose rates differ in the last
digits; hand in both where the script asks for both, and each is read under its
own name. The engine never works a rate out over a third currency, as TradingView
doesn't: without the pair the script stops with
`currency_conversion_rate_unavailable`, or gets na where it passes
`ignore_invalid_currency = true`.

## The facts of a market {#market_facts}

The engine doesn't guess a market's hours, price step or days off from the name of a
symbol. You say them: in a JSON file, by choosing a market profile, or with both.

`--syminfo FILE` names the file, in `pineforge-run`, in `pineforge-live` and in
`docker/run_json.py`; for the container it is `PINEFORGE_SYMINFO`. One file means the
same to all of them. [Its names](../../docker/README.md#instrument-metadata-pineforge_syminfo)
stand in the guide of the container.

A market profile is such a file that comes with PineForge. It holds the facts of one
kind of market and says on which day they were checked and how far its days off reach, if
it has any. No prices come with it.

| You want to | Write |
| --- | --- |
| run with a profile | `--market-profile NAME`, in the three programs; `PINEFORGE_MARKET_PROFILE` for the container |
| see which there are | `--list-market-profiles`, in `pineforge-run` and in `pineforge-live` |
| see what one says | `--show-market-profile NAME`, in the same two |

What the last one prints is a whole file for `--syminfo`: save it and change what you like.

What you say yourself counts first, name by name. Then comes the profile, and last the
engine's own value. `null` and an empty text say nothing.

- With `pineforge-live` a pair `--syminfo NAME=VALUE` counts before the file, on either
  side of it. `--session`, `--timezone` and `--symbol` count before the file's `session`,
  `timezone` and `tickerid`.
- Your own list of days off, `session_holidays`, takes the place of the profile's list; the
  two are not joined. With one date in it every other day off of the profile counts as a trading
  day.
- The hours of single dates, `session_corrections`, are joined, date by date. What you say of a
  date counts, and the other dates stay: a short day of your own takes none of the profile's
  away. Those on the line of `pineforge-live` go before the ones in your file in the same way.
  To be rid of a date, name it with the market's usual hours. An empty list takes none away.
- So a single day off, such as a closing at short notice, goes into `session_corrections`, with the
  word `DAYOFF` for its hours: `{"session_corrections": [[20270720, "DAYOFF"]]}` in your file, or
  `--syminfo session_corrections=20270720=DAYOFF` on the line of `pineforge-live`. It joins the
  profile's days off.
- A date that you name in one of these two lists leaves the profile's other one, too.
- Your `session` without a `timezone` is meant in the profile's time zone. Without a profile
  it is in UTC.

Some names state one fact together. Say one of them, and the others of the profile that would
speak against it go:

| You say | The profile's own no longer count |
| --- | --- |
| `mintick` | `pricescale`, `minmove`, `variable_tick_size` |
| `pricescale` and `minmove` | `mintick`, `variable_tick_size` |
| one of these two, or `variable_tick_size` | `pricescale`, `minmove` |
| `mincontract` | `qty_step` |
| another `timezone` | `session`, `session_corrections`, `regular_hours`, `extended_hours` |
| another `session` | `session_corrections` |
| `symbol_calendar_days`, the list of all trading days | `session_holidays`, `session_corrections` |

So with another `timezone` say the `session`, too: without it the run is refused. That goes for
another spelling of the same zone as well, such as `US/Eastern` beside `America/New_York`.
Round the clock the hours are the same in every zone, and they stay. `0930-1600:23456` is no
other session than `0930-1600`.

Where one price step is several units of the last decimal, as 0.05 is with two decimals, give
`pricescale` and `minmove` (here 100 and 5) instead of `mintick`: the step alone doesn't tell
them. Only then do a script's prices have the same last digit as on TradingView. The script reads
the step of the two, here 5 / 100, as `syminfo.mintick`.

Take the step from your own market, not from an example. With 0.01 for a coin of 0.02 dollars every
fill is at 0.02. A run says so once, on the screen and in its report (`price_step_too_coarse`,
@ref report_schema), when more than two thirds of the prices of its last 250 chart bars lie between
two steps. A step twice as coarse isn't noticed: half of the prices lie on it. Prices adjusted for
splits or dividends lie between steps as well; then the step is right. If you name no step, the run
counts in 0.01 and says that, too (`price_step_not_given`), when those prices don't fit it or when the
script gives something in steps, such as `loss=50`.

A script counts in one step at every price, as on TradingView, where `syminfo.mintick` is today's. So
name `mintick` beside a `variable_tick_size` table as well. The table counts for a C++ program alone.

On the line of `pineforge-live` a price step or a `mincontract` takes the same names away from
your file, and another `--symbol` takes away its `ticker`, `pro_name`, `prefix` and `root`. The
hours in your file stay as they are.

A profile can come without days off. A live run counts each weekday as a trading day then; over
history the bars of most markets show the days off. They don't for the types `forex`, `cfd` and
`crypto`, nor on hours that leave no close between two days, such as `1700-1700`. And they don't
show a holiday with some hours of trading, as many futures markets have it. The exchange counts
these bars for its next trading day, and a chart of days that the run makes of shorter bars has
one bar too many for each such holiday. Name the days off in `session_holidays`: write
`{"session_holidays": [20300101, 20300121]}` with the dates of your market into a file and give that
beside the profile. Name all of them, those of the past and those with some hours of trading, too, and
those of the same year ahead of your first bar, such as 1 January:
with one date named every other weekday counts as a trading day. An empty list says that there are
none, and then a run doesn't ask after dates for which the exchange's daily file has no bar (@ref mtf).
The list of names says which profiles have no days off, and a run with one of them says it,
too: in the report and on the screen, and `pineforge-live` with a warning at its start. When a
profile's days off end ahead of the last bar, you read that in the same places, and a live run that
comes to their end says it then. With which year they begin stands in the `source` of the profile. If
your data are older, name all days off yourself, from the beginning of their first year on: your list
takes the place of the profile's.

With a profile or without one a run also names the first date without a bar that nobody has told,
where a day, a week or a month that a script asks for can be wrong around it
(`untold_days_without_bars`, @ref report_schema), and the first one that looks like a holiday with
some hours of trading (`holidays_counted_as_days`).

The report names the profile, its day and the sum of its file, the names that you have
set over it, whose days off counted, and of each date with hours of its own whether it is the
profile's or yours (`applied_runtime.market_profile`). `pineforge-live` says the same in one
line at its start, of these dates only how many there are, and keeps all these facts in its
ledger, those of your file among them. When a later version of PineForge has a changed
profile, the ledger goes on by its own facts and takes the profile's days from that of its
last bar on ([the runner's guide](../../runner/README.md) has the rules).

For US shares there are two profiles. Both name the days off from 2000 to 2028, and from July
2019 on the days that end early, such as the day after Thanksgiving, without the two of 2020:

- `us-shares` is for a file with the regular hours alone, and for every chart of days, weeks
  or months.
- `us-shares-extended` is for a chart of minutes or hours whose file has early and late bars,
  as TradingView's chart with extended hours has them. There the bars of an hour open at
  4:00, 5:00 and so on. In a chart of days these bars would count, too, and in the days that
  a script requests on TradingView they don't.

  On a day before July 2019 that ended early, and on the two of 2020, no bar of such a chart has
  `session.islastbar`, and the bars from 13:00 on count as regular trading, as on TradingView's
  charts. Name such a day only if you want the exchange's own hours, as
  `[20181123, "0400-1700"]` in `session_corrections`; the days of the profile stay.

When your bars are those of the other profile, the run names it, in the report's notes and on
the screen. `pineforge-live` refuses bars that don't fit the hours, so it names the other one
ahead of the refusal. For its chart of days take the early and late bars out of the files.

`binance-ethusdt-perpetual` has Binance's own smallest quantity for its contract on Ether.
TradingView rounds the sizes of this contract to another step. So a size that your script works
out from its equity can differ from TradingView's in the last digits, and now and then a later
trade with it. To compare the two, read `syminfo.mincontract` in a script on your chart there
and say that number yourself: as `mincontract` in your file, or as
`--syminfo mincontract=NUMBER` on the line of `pineforge-live`.

A profile knows neither your symbol nor your feed. Say `tickerid`, `closing_prints` and the
rates between currencies yourself.

`trades_at_zero` says whether a market can trade at 0 or below, as a spread can. Some price files
write a time without a trade as a row of noughts, and a run would trade at that price. So without
the word a run refuses a chart with a price of 0 and names the line. If nothing traded then, leave
the row out. If this market really trades at 0, say `"trades_at_zero": true`. A file with a price
below 0 needs no such word. What `pineforge-live` does with a price of 0 in its feed stands in
[the runner's guide](../../runner/README.md#a-price-of-0).

A feed can pause where the hours go on, as many feeds for gold do from 17:00 to 18:00 each
day. A live run stops on the first such evening then, because bars are missing. Put a
`time` line in front of the next bar: it says that nothing traded up to that time, as
[the runner's guide](../../runner/README.md#confirmed-ohlcv-mode) shows.

## Configuration is per-handle

Configuration values stick to the **handle**, not the run. They apply
to every #run_backtest on that handle until overwritten or
#strategy_free is called.

One-shot backtests reset broker and report state before every run, while these
configuration values persist on the handle. Fresh handles remain a clear
default for parameter sweeps (see [Lifecycle](@ref lifecycle)):

```c
for (int len = 10; len <= 30; len += 2) {
    pf_strategy_t s = strategy_create(NULL);
    strategy_set_override(s, "initial_capital", "100000");

    char buf[16]; snprintf(buf, sizeof buf, "%d", len);
    strategy_set_input(s, "Length", buf);

    pf_report_t r = {0};
    run_backtest(s, bars, n, &r);
    report_free(&r);
    strategy_free(s);
}
```
