# Strategy lifecycle {#lifecycle}

@tableofcontents

A PineForge backtest is a four-step pipeline. Each step maps to one
function in `<pineforge/pineforge.h>`.

```
strategy_create()  →  configure()  →  run_backtest_full()  →  read pf_report_t
       │                  │                    │                       │
       ▼                  ▼                    ▼                       ▼
  pf_strategy_t      set_input /          fills pf_report_t       report_free()
                     set_override                                  strategy_free()
```

## 1. Allocate a strategy handle

```c
pf_strategy_t s = strategy_create(NULL);
if (!s) {
    /* allocation failure — out of memory */
    return -1;
}
```

The argument is reserved for future use; pass `NULL` today. Each handle
owns its own state machine and is **not thread-safe** — one handle per
worker thread. What is to run at the same time gets a process of its own: two
runs at once in one process can give wrong trades, and no error says so
([Multi-strategy harness](@ref examples_multi) says why).

## 2. Configure (optional)

Override Pine `input.*()` values, `strategy(...)` declaration params, or
runtime knobs **before** calling `run_backtest`. Calls made after a run
are accepted but only take effect on subsequent runs.

```c
strategy_set_input    (s, "Length",          "21");
strategy_set_input    (s, "Use Trend Filter","true");
strategy_set_override (s, "initial_capital", "100000");
strategy_set_override (s, "commission_value","0.04");
strategy_set_trace_enabled(s, 1);   /* enable @pf-trace capture */
```

Full list of recognised override keys is on the
[Configuration](@ref configuration) page.

## 3. Push bars and run

```c
pf_bar_t *bars = load_my_ohlcv(&n);
pf_report_t r  = {0};

run_backtest_full(s, bars, n,
                  /* input_tf  */ "15",
                  /* script_tf */ "15",
                  /* magnifier */ 1, /* samples */ 4,
                  PF_MAGNIFIER_ENDPOINTS,
                  &r);
```

Or, to detect the timeframe and run the bar magnifier as the script declares:

```c
run_backtest(s, bars, n, &r);
```

### The last chart bar of a historical run {#lifecycle_historical_calendar_tail}

A chart bar is calculated when it is over, and so is the last one. An unfinished
bar is not calculated, on every timeframe, with and without a range. So a run
that joins the chart's bars from smaller ones needs all rows of the last bar.
Where they stop inside it, the run ends with the bar before: the script does not
run on the unfinished one, and no order fills in its rows. A native host can ask
for the unfinished one with `calculate_unfinished_period` (@ref native_engine).

The last bar is over in each of these cases:

- Its rows reach the end of its trading by the market's hours. A print exactly at
  the close is such a row. Hours that name no days mean Monday to Friday, so a
  week of a stock ends with Friday's close. Without hours the market never
  closes, and the week ends on Sunday at midnight. A date that the hours leave
  out can trade all the same, such as a Saturday with a special session. Its
  trading ends at the close that the hours have on any other date. If its rows
  end earlier, the bar of that day waits for a row of a later date. Give the date
  its own hours with `strategy_add_syminfo_session_correction`, and the bar is
  over where these close.
- The days that the run was given leave no trading in it behind the last row. A
  week ends on Thursday when Friday is a holiday, and a bar of 60 minutes ends
  with a day that closes early. A daily bar that the exchange has for a holiday
  and the next trading date together ends with that date (@ref timeframes).
  `strategy_add_syminfo_session_holiday`,
  `strategy_add_syminfo_session_correction` and a calendar of the trading days
  give them.
- The chart's own bar was handed in with `strategy_set_chart_bars`, or a later
  one was.
- The rows go on behind it, and the run ends there by `series_end_ms`.

To end a run before its rows do, set `series_end_ms` with
`strategy_set_syminfo_metadata`, in epoch milliseconds. The last bar is then the
one that opens last at or before that time, as the chart shows its opens, and it
is whole, as the last bar of a range is on TradingView. Its rows count also after
that time, so hand in all of them and at least the row that follows. What comes
behind the bar is not part of the run. Where a script asks for the chart's last
bars alone, with `calc_bars_count`, the last bar is the one that opens last before
that time. A live run and a [range](@ref selected_windows_walk_forward) end in
their own way and do not read this setting.

Input of the chart's own timeframe is whole. A last bar that is not calculated
makes no input, and a requested period that is still open stays open. A live run
keeps the unfinished bar of its warm-up and goes on with it. The two settings for
a bar that is still forming have [rules of their own](@ref live_surface).

### Continue from historical bars into realtime trades

Use the stream lifecycle when the data source changes but the strategy
instance must not. `strategy_stream_begin()` executes the confirmed OHLCV
warmup once. Every later operation advances the same broker, equity, pending
orders, Pine variables, TA objects, `request.security()` evaluators, and any
partially formed higher-timeframe candle.

```c
pf_bar_t *history = load_confirmed_ohlcv(&history_n);

if (strategy_stream_begin(s, history, history_n, "1", "1") != 0)
    fail(strategy_get_last_error(s));

for (;;) {
    pf_trade_tick_t tick = next_normalized_trade();
    if (strategy_stream_push_tick(s, &tick) != 0)
        fail(strategy_get_last_error(s));

    /* Also in a quiet market: up to when the provider says that no trade is still to
       come. With the computer's own time the next trade would lie before it and be refused. */
    int64_t ms;
    if (no_trade_before(&ms) && strategy_stream_advance_time(s, ms) != 0)
        fail(strategy_get_last_error(s));
    if (should_stop()) break;
}

strategy_stream_end(s, 0);  /* partial input bar remains unconfirmed */

pf_report_t r = {0};
strategy_stream_fill_report(s, &r);
```

The default strategy cadence remains close-only. Resting broker orders are
checked on every normalized trade, so stop/limit fills use the observed source path
and a market order from the preceding close fills on the first subsequent
trade. `strategy_stream_push_ticks()` is the batch equivalent for replay and
reduces FFI overhead without changing tick semantics.

The warmup's last bar must be confirmed. Begin normalized trades at or after
the next input-bar open. Call `strategy_stream_advance_time()` at confirmed boundaries;
it closes elapsed bars and skips configured out-of-session intervals. A bar of
a day, a week or a month ends with the trading of its last day, by the session
and the run's lists. A native host also gets a zero-volume bar at the last
price for each quiet in-session interval, unless its run sets
`quiet_interval_bars` to `false`; a Pine strategy gets none. Normally end with
`finalize_partial_input_bar = 0` to avoid treating an open bar as confirmed.

See [Historical to realtime streaming](@ref streaming) for the complete tick
validation rules, a contiguous-replay example, and the runnable Python
tutorial.

The runtime fills `r` in place — the `pf_report_t` struct itself is
caller-owned (typically stack-allocated), but the arrays it points to
(`trades`, `security_diag`, `trace`, `trace_names`, `equity_curve`,
`broker_state_hash`) are heap-allocated
inside the runtime.

## 4. Consume the report

See [Report schema](@ref report_schema) for every field. Quick summary:

```c
printf("Trades: %d  Net PnL: %.2f\n", r.trades_len, r.net_profit);

for (int i = 0; i < r.trades_len; ++i) {
    pf_trade_t t = r.trades[i];
    printf("  [%c] entry %.4f -> exit %.4f  pnl %.2f\n",
           t.is_long ? 'L' : 'S',
           t.entry_price, t.exit_price, t.pnl);
}
```

## 5. Free everything

Both calls are mandatory. `report_free` is idempotent; `strategy_free`
accepts `NULL` and frees a handle once. Order matters: free the
**report first**, then the **handle** — the report's `trace_names`
strings are owned by the live handle.

```c
report_free(&r);   /* releases every array the report points to */
strategy_free(s);  /* releases the handle */
```

@warning Calling `strategy_free()` while `r.trace_names` is still in use
leaves dangling pointers — the trace name string table lives on the
strategy, not the report.

## Handle reuse and continuous streams

Calling #run_backtest or #run_backtest_full starts a new backtest and resets
per-run broker/report state. The `strategy_stream_*` lifecycle is the explicit
way to preserve and continue state across historical and realtime sources.

For parameter sweeps, walk-forward windows, or any A/B comparison,
**create a fresh handle per run**. The loop needs a library that the image has
compiled ([Lesson 6](@ref lesson_live)): the one that `tutorial/run.sh` builds hasn't got
`strategy_set_input_checked`, and the linker says so:

```c
for (int len = 10; len <= 30; len += 2) {
    pf_strategy_t s = strategy_create(NULL);

    char buf[16]; snprintf(buf, sizeof buf, "%d", len);
    char why[200];
    pf_report_t r = {0};
    /* Says so if the script hasn't got that name, or allows no such value. */
    if (strategy_set_input_checked(s, "Length", buf, why, sizeof why) != PF_SETTINGS_OK) {
        printf("len=%d  FAILED: %s\n", len, why);
    } else {
        run_backtest(s, bars, n, &r);
        /* A script can stop in the middle: the report then holds the trades up to there. */
        if (*strategy_get_last_error_code(s))
            printf("len=%d  FAILED: %s\n", len, strategy_get_last_error(s));
        else
            printf("len=%d  pnl=%.2f\n", len, r.net_profit);
    }

    report_free(&r);
    strategy_free(s);
}
```

This is the canonical sweep loop. See `tutorial/run_advanced.py` for the
Python equivalent and [Parameter sweep](@ref examples_python_sweep) for
the annotated walkthrough.

## Errors and partial state

The one-shot `run_backtest*` calls return through
#strategy_get_last_error. Stream lifecycle calls additionally return `0` on
success and `-1` on failure. In both cases, read
#strategy_get_last_error for the detailed message.

Beside the message, #strategy_get_last_error_code names the failure with a
stable code from a closed vocabulary, `""` exactly when the most recent run or
setter recorded none, and #strategy_get_last_error_args gives its typed
arguments as canonical JSON. Decide that a run failed from the code, not from
the message: a script stopped by `runtime.error()` with an empty message fails
with the message `""` and the code `strategy_runtime_error`. Both have the
message's lifetime. [Run-failure codes](@ref run_failure_codes) lists every
code and its rules.

- **Allocation failure** in `strategy_create` returns `NULL`. Always check.
- **Empty bar feed** (`n == 0`) is valid — the report is filled with zero
  counts and an empty trade list.
- **Invalid timeframes, reordered ticks, and replayed trade ids** are rejected
  without unwinding a C++ exception across the C boundary.
