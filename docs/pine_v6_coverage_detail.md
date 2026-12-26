# Pine v6 coverage, name by name

> For each name of Pine Script version 6 this page says what PineForge 2.0.0 does with it: the engine together with pineforge-codegen of the same version number. [`coverage.md`](coverage.md) tells the same by subject. If a script is refused, [the converter's list of refusals](https://github.com/pineforge-4pass/pineforge-codegen-oss/blob/main/docs/refusals.md) says what the message means and what to do.

| Mark | What it means |
|---|---|
| ✅ Runtime | The engine has a class or a function for it. |
| 🔧 Transpiler | The converter writes the C++ for it. |
| ⏭️ Parse-and-skip | Taken, without an effect on trades: drawings, plots, tables, alerts. |
| ⚠️ No data | Taken with a note. The value reads `na` where it only reaches plots, alerts, tables or logs. Where it can reach a trade, the run stops with an error at the place that reads it. |
| ❌ Unsupported | Refused when the script is converted, with a message that names it and its place. |

Everything marked ✅ or 🔧 runs. Some forms of a call can still be refused although the name is taken; the message says which.

## What 2.0.0 refuses

| Name | Why |
|---|---|
| `indicator()` and `library()` scripts, `export` in a strategy | PineForge runs strategies. A library that a strategy imports is taken when its source is handed in (`transpile(..., libraries=...)`). |
| `footprint.*` and `volume_row.*` | They need single trades. One member is read: `delta()` of a footprint that a request of another symbol returns. |
| `dividends.future_*` and `earnings.future_*` | Their data isn't loaded. |
| `ticker.heikinashi()` of another symbol | The candles are worked out for the chart's own symbol alone. |

## What needs data that you hand in

| Name | Without the data |
|---|---|
| `request.financial()`, `request.dividends()`, `request.earnings()`, `request.splits()` | As under ⚠️. With it they read the recorded answers (`strategy_set_recorded_series`). |
| `request.footprint()` | As under ⚠️. `delta()` reads a column of the other symbol's bars. |
| `request.economic()`, `request.quandl()`, `request.seed()`, and the other types of chart: `ticker.kagi()`, `ticker.linebreak()`, `ticker.pointfigure()`, `ticker.renko()` | As under ⚠️. There is no way to hand the data in. |
| `ticker.modify()` of another symbol, or with a `session`, an `adjustment`, `backadjustment` or `settlement_as_close` | As under ⚠️. There is no way to hand the data in. |
| `request.currency_rate()` | The run stops, or the value is `na` with `ignore_invalid_currency = true`. With it the call reads the rates of the pair (`strategy_set_currency_rate_series`). |
| `strategy.convert_to_account()`, `strategy.convert_to_symbol()` | The amount comes back unchanged, with a warning. |
| Facts of `syminfo`, such as `root`, `sector`, `mincontract`, `expiration_date`, `recommendations_*` and `target_price_*` | `na`, with a note at each read. |

## How to read the tables

Each table holds one group of names in the order of [Pine's reference](https://www.tradingview.com/pine-script-reference/v6/): types, variables, constants, functions, keywords, operators, annotations. "Backing" names what does the work: a class or a function of the engine, whose headers lie under `include/pineforge/`, or the C++ that the converter writes.

On 23 December 2026 every row that said "unsupported" or "unknown" was held against the engine and the converter of 2.0.0, and with them the constants, the requests, the facts of the symbol and the functions of `ticker`. The other rows are corrected one by one when their names change. A date in a note tells when that behaviour changed.

## What does nothing in a backtest

Plots, colours, tables, polylines and the visual setters of lines, boxes and labels are taken and draw nothing. `alert()` and `alertcondition()` send nothing.

Some words have a fixed value there: `ask` and `bid` are `na` on every bar, `timenow` is the opening time of the bar, and `chart.left_visible_bar_time` and `chart.right_visible_bar_time` are 0.

---

## Per-namespace tables

### Types (Pine type keywords)

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `array` | type | 🔧 Transpiler | `std::vector<T>` emitted by transpiler | No runtime array module |
| `bool` | type | ✅ Runtime | C++ `bool` via `na.hpp` | |
| `box` | type | ✅ Runtime | `Box` handle, geometry as data in `drawing.hpp` | Visual setters are accepted no-ops |
| `chart.point` | type | ✅ Runtime | `ChartPoint` aggregate in `drawing.hpp` | |
| `color` | type | ✅ Runtime | `color.hpp` — 17 named ARGB constants + helpers | |
| `const` | type/qualifier | 🔧 Transpiler | C++ `const` | |
| `float` | type | ✅ Runtime | C++ `double` via `na.hpp` | |
| `footprint` | type | ❌ Unsupported | Hard-reject via `UNSUPPORTED_NAMESPACES` (`support_checker.py`) | Requires tick-level data the engine does not consume |
| `int` | type | ✅ Runtime | C++ `int` via `na.hpp` | |
| `label` | type | ✅ Runtime | `Label` handle, geometry and text as data in `drawing.hpp` | Visual setters are accepted no-ops |
| `line` | type | ✅ Runtime | `Line` handle, geometry as data in `drawing.hpp` | Visual setters are accepted no-ops |
| `linefill` | type | ✅ Runtime | `Linefill` handle in `drawing.hpp` | |
| `map` | type | ✅ Runtime | `PineMap<K,V>` in `map.hpp`, emitted by the transpiler | End-to-end with keys of a simple type or an enum and values of any type that an array holds, with a history (`m[1]`), too; maps of arrays, maps or matrices and ambiguous inferred specializations fail closed |
| `matrix` | type | ✅ Runtime | `matrix.hpp` / `generic_matrix.hpp` | |
| `polyline` | type | 🔧 Transpiler | A handle in the generated code that knows whether the polyline still stands | Nothing is drawn |
| `series` | type/qualifier | ✅ Runtime | `series.hpp` — `Series<T>` ring buffer | |
| `simple` | type/qualifier | 🔧 Transpiler | Compile-time qualifier; transpiler handles | |
| `string` | type | 🔧 Transpiler | C++ `std::string` | |
| `table` | type | ⏭️ Parse-and-skip | Drawing object; no runtime | |
| `volume_row` | type | ❌ Unsupported | Hard-reject via `UNSUPPORTED_NAMESPACES` (`support_checker.py`) | Same reason as `footprint` |

### Variables — bar data

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `ask` | var | ⏭️ Parse-and-skip | `na` on every bar | Pine gives the quote on single trades alone |
| `bar_index` | var | ✅ Runtime | `bar_index_` on `BacktestEngine` | |
| `bid` | var | ⏭️ Parse-and-skip | `na` on every bar | Pine gives the quote on single trades alone |
| `close` | var | ✅ Runtime | `current_bar_.close` on `BacktestEngine` | |
| `dayofmonth` | var | 🔧 Transpiler | `pine_<field>(current_bar_.timestamp, syminfo_.timezone)` in `session_time.hpp` (`BAR_BUILTINS`) | 2026-06-10: exchange-TZ aware per Pine spec (was UTC `_bar_dayofmonth()`); value-identical on UTC data |
| `dayofweek` | var | 🔧 Transpiler | `pine_<field>(current_bar_.timestamp, syminfo_.timezone)` in `session_time.hpp` (`BAR_BUILTINS`) | 2026-06-10: exchange-TZ aware (was UTC) |
| `high` | var | ✅ Runtime | `current_bar_.high` on `BacktestEngine` | |
| `hl2` | var | 🔧 Transpiler | `(high+low)/2` emitted inline | |
| `hlc3` | var | 🔧 Transpiler | `(high+low+close)/3` emitted inline | |
| `hlcc4` | var | 🔧 Transpiler | `(high+low+close+close)/4` emitted inline | |
| `hour` | var | 🔧 Transpiler | `pine_<field>(current_bar_.timestamp, syminfo_.timezone)` in `session_time.hpp` (`BAR_BUILTINS`) | 2026-06-10: exchange-TZ aware (was UTC) |
| `last_bar_index` | var | ✅ Runtime | Computed from bar count in run loop | |
| `last_bar_time` | var | ✅ Runtime | Timestamp of last bar | |
| `low` | var | ✅ Runtime | `current_bar_.low` on `BacktestEngine` | |
| `minute` | var | 🔧 Transpiler | `pine_<field>(current_bar_.timestamp, syminfo_.timezone)` in `session_time.hpp` (`BAR_BUILTINS`) | 2026-06-10: exchange-TZ aware (was UTC) |
| `month` | var | 🔧 Transpiler | `pine_<field>(current_bar_.timestamp, syminfo_.timezone)` in `session_time.hpp` (`BAR_BUILTINS`) | 2026-06-10: exchange-TZ aware (was UTC) |
| `na` | var/fn | ✅ Runtime | `na.hpp` — `na<T>()` generic, `is_na(...)` | |
| `ohlc4` | var | 🔧 Transpiler | `(open+high+low+close)/4` inline | |
| `open` | var | ✅ Runtime | `current_bar_.open` on `BacktestEngine` | |
| `second` | var | 🔧 Transpiler | `pine_<field>(current_bar_.timestamp, syminfo_.timezone)` in `session_time.hpp` (`BAR_BUILTINS`) | 2026-06-10: exchange-TZ aware (was UTC) |
| `time` | var | ✅ Runtime | `current_bar_.timestamp` | |
| `time_close` | var | ✅ Runtime | `pine_time_close(...)` in `session_time.hpp` | |
| `time_tradingday` | var | ✅ Runtime | `pine_time_tradingday(bar_ms, session, tz)` in `session_time.hpp` | 00:00 UTC of the date of the bar's trading day, its session day in `syminfo_.timezone` (#1384); DST-edge fallback for Havana/Lord_Howe. On the chart `PineStrategyHost::pine_time_tradingday_calendar` adds the days that the run lists: a bar behind an early close has `na`, as `time("D")` has (`tests/test_bars_behind_an_early_close.cpp`). On a bar of several days, of a week or of a month, the chart's or a requested one, it is the last trading day in the bar |
| `timenow` | var | 🔧 Transpiler | The current bar's `time` (`current_bar_.timestamp`); codegen warns it is not wall-clock time | |
| `volume` | var | ✅ Runtime | `current_bar_.volume` on `BacktestEngine` | |
| `weekofyear` | var | 🔧 Transpiler | `pine_<field>(current_bar_.timestamp, syminfo_.timezone)` in `session_time.hpp` (`BAR_BUILTINS`) | 2026-06-10: exchange-TZ aware (was UTC); the ISO 8601 week: the one with the year's first Thursday is week 1 (#1781) |
| `year` | var | 🔧 Transpiler | `pine_<field>(current_bar_.timestamp, syminfo_.timezone)` in `session_time.hpp` (`BAR_BUILTINS`) | 2026-06-10: exchange-TZ aware (was UTC) |

### Variables — barstate

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `barstate.isconfirmed` | var | ✅ Runtime | `is_last_tick_` (batch approx.) | |
| `barstate.isfirst` | var | ✅ Runtime | `bar_index == 0` (compiler-handled) | |
| `barstate.ishistory` | var | ✅ Runtime | always `true` in batch; in a stream `false` on every new bar (`stream_is_realtime()`) | |
| `barstate.islast` | var | ✅ Runtime | `barstate_islast_` | |
| `barstate.islastconfirmedhistory` | var | ✅ Runtime | `barstate_islast_` in batch (true on the run's final bar); in a stream the warmup's last bar | Approximation; codegen warns |
| `barstate.isnew` | var | ✅ Runtime | `is_first_tick_` | |
| `barstate.isrealtime` | var | ✅ Runtime | always `false` in batch; in a stream `true` on every new bar (`stream_is_realtime()`) | |

### Variables — chart

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `chart.bg_color` | var | ⏭️ Parse-and-skip | Cosmetic read (`COSMETIC_MEMBERS` in `support_checker.py`): a warning and a default colour | |
| `chart.fg_color` | var | ⏭️ Parse-and-skip | Cosmetic read (`COSMETIC_MEMBERS` in `support_checker.py`): a warning and a default colour | |
| `chart.is_heikinashi` | var | 🔧 Transpiler | Constant `false` | |
| `chart.is_kagi` | var | 🔧 Transpiler | Constant `false` | |
| `chart.is_linebreak` | var | 🔧 Transpiler | Constant `false` | |
| `chart.is_pnf` | var | 🔧 Transpiler | Constant `false` | |
| `chart.is_range` | var | 🔧 Transpiler | Constant `false` | |
| `chart.is_renko` | var | 🔧 Transpiler | Constant `false` | |
| `chart.is_standard` | var | 🔧 Transpiler | Constant `true` (the chart's bars are plain ones) | |
| `chart.left_visible_bar_time` | var | ⏭️ Parse-and-skip | Cosmetic read (`COSMETIC_MEMBERS` in `support_checker.py`): a warning and `0` | Viewport/UI concept; no batch equivalent |
| `chart.right_visible_bar_time` | var | ⏭️ Parse-and-skip | Cosmetic read (`COSMETIC_MEMBERS` in `support_checker.py`): a warning and `0` | Viewport/UI concept; no batch equivalent |

### Variables — dividends / earnings / splits

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `dividends.future_amount` | var | ❌ Unsupported | Hard-reject via `UNSUPPORTED_NAMESPACE_VARS` (`support_checker.py`) | Transpile-time reject, NOT a runtime na-return |
| `dividends.future_ex_date` | var | ❌ Unsupported | Hard-reject via `UNSUPPORTED_NAMESPACE_VARS` | Transpile-time reject |
| `dividends.future_pay_date` | var | ❌ Unsupported | Hard-reject via `UNSUPPORTED_NAMESPACE_VARS` | Transpile-time reject |
| `earnings.future_eps` | var | ❌ Unsupported | Hard-reject via `UNSUPPORTED_NAMESPACE_VARS` | Transpile-time reject |
| `earnings.future_period_end_time` | var | ❌ Unsupported | Hard-reject via `UNSUPPORTED_NAMESPACE_VARS` | Transpile-time reject |
| `earnings.future_revenue` | var | ❌ Unsupported | Hard-reject via `UNSUPPORTED_NAMESPACE_VARS` | Transpile-time reject |
| `earnings.future_time` | var | ❌ Unsupported | Hard-reject via `UNSUPPORTED_NAMESPACE_VARS` | Transpile-time reject |

### Variables — drawing object collections

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `box.all` | var | 🔧 Transpiler | Each reading makes an array of the boxes that stand, oldest first | An array like every other one |
| `label.all` | var | 🔧 Transpiler | The same for labels | The same |
| `line.all` | var | 🔧 Transpiler | The same for lines | The same |
| `linefill.all` | var | 🔧 Transpiler | The same for linefills | The same |
| `polyline.all` | var | 🔧 Transpiler | The same for polylines | The same |
| `table.all` | var | 🔧 Transpiler | The same for tables | At most one table for each of the nine places of the chart |

### Variables — session

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `session.isfirstbar` | var | ✅ Runtime | `session_isfirstbar_` on the Pine host, worked out by `SessionWords` (`src/source/session_words.hpp`) when the script reads it, from the trading day that holds the bar: the first bar that came of a session, with the pre-market bars of its date. A comma in the hours begins another session, a `U` goes on with the same one; on a 1D+ chart every bar (the bar is its whole session). Inside a `request.security` payload this flag and the three below speak of the requested bar, whatever the request's `lookahead` and timeframe and the chart's hours are | |
| `session.isfirstbar_regular` | var | ✅ Runtime | The regular session day's first bar, `PineStrategyHost::session_isfirstbar_regular_`; where the chart has early bars `session.isfirstbar` is the pre-market's first bar instead. The transpiler lowers it to that member | |
| `session.islastbar` | var | ✅ Runtime | `session_islastbar_` on the Pine host, worked out by `SessionWords` when the script reads it: the bar that ends with the trading of its session, as recorded on TradingView, and on a chart with post-market bars with the post-market. A day that brings no bar there has none. The end comes from a list of days and, on a day the list does not name, from the usual hours. Such a list is a session correction, a session holiday or TradingView's calendar for the symbol (`PineStrategyHost::set_symbol_calendar`, the harness's `PINEFORGE_RUN_SESSION_CALENDAR`), which can go on past an early close of the feed. Without a list of days, over history and on a chart of the regular hours alone, it is the last bar before the next day; on a market that never closes the hours alone tell it. The print at a close is the last bar where it has one of its own. A chart has post-market bars by `session_kind`, or, where the hours of such trading are known, its bars show it (`shown_beside_hours`, `src/shown_by_rows.hpp`). They end with the `extended_hours`, or at 20:00 local without them, and later where two days before have shown it. On a 1D+ chart every bar (the bar is its whole session) | |
| `session.islastbar_regular` | var | ✅ Runtime | The regular session day's last bar by the same rule, `PineStrategyHost::session_islastbar_regular_`; on an extended-hours chart `session.islastbar` is the bar that reaches the end of the post-market instead. The transpiler lowers it to that member | |
| `session.ismarket` | var | ✅ Runtime | `session_ismarket_` on the Pine host, worked out by `SessionWords` when the script reads it: whether the bar trades in one of the parts of its day. A bar behind an early close, in the usual hours, is in market, too, unless the chart has post-market bars. A chart bar that opens inside a break and holds the reopening is in market, whether a `U` or a comma tells the break, and so are a weekday-masked overnight session's Sunday open (`1700-1600:23456`) and every bar of `0000-2400`; always true on a 1D+ chart. Inside a `request.security` payload it is the requested bar's own flag, for every symbol and timeframe, with lookahead and on an extended-hours chart too, as are the four flags above. A requested bar that opens inside a break and holds the reopening is in market only where a `U` tells the break: with `0900-1130,1230-1500` the hourly bar of 12:00 is not. The transpiler lowers it to that member | |
| `session.ispostmarket` | var | ✅ Runtime | `pine_session_ispostmarket(...)` — from the session day's last close over every window to the end of the symbol's `extended_hours` on that date, or to 20:00 local without them (later where two days before have shown it), on a short day as much sooner, on a bar not in session; none for a session that spans 24 hours or wraps midnight; always false on a 1D+ chart | |
| `session.ispremarket` | var | ✅ Runtime | `pine_session_ispremarket(...)` — from the start of the symbol's `extended_hours` on that date, or from 04:00 local without them, to the session day's first open over every window, on a bar not in session; none for a session that spans 24 hours or wraps midnight; always false on a 1D+ chart | |

### Variables — strategy

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `strategy.account_currency` | var | ✅ Runtime | Declared account currency; `syminfo_.currency` when omitted or `currency.NONE` | |
| `strategy.avg_losing_trade` | var | ✅ Runtime | `avg_losing_trade()` | |
| `strategy.avg_losing_trade_percent` | var | ✅ Runtime | `avg_losing_trade_percent()` | |
| `strategy.avg_trade` | var | ✅ Runtime | `avg_trade()` | |
| `strategy.avg_trade_percent` | var | ✅ Runtime | `avg_trade_percent()` | |
| `strategy.avg_winning_trade` | var | ✅ Runtime | `avg_winning_trade()` | |
| `strategy.avg_winning_trade_percent` | var | ✅ Runtime | `avg_winning_trade_percent()` | |
| `strategy.closedtrades` | var | ✅ Runtime | `trades_.size()` | |
| `strategy.closedtrades.first_index` | var | 🔧 Transpiler | Always `0` (`visit_expr.py`): every closed trade is kept, as TradingView does in a run over a chosen range | On the chart itself TradingView keeps the newest 9,000 trades and counts from there |
| `strategy.equity` | var | ✅ Runtime | `current_equity() + open_profit(current_bar_.close)` | |
| `strategy.eventrades` | var | ✅ Runtime | The closed trades with a profit of exactly 0 (`eventrades()`) | |
| `strategy.grossloss` | var | ✅ Runtime | `gross_loss()` | |
| `strategy.grossloss_percent` | var | ✅ Runtime | `grossloss_percent()` | |
| `strategy.grossprofit` | var | ✅ Runtime | `gross_profit()` | |
| `strategy.grossprofit_percent` | var | ✅ Runtime | `grossprofit_percent()` | |
| `strategy.initial_capital` | var | ✅ Runtime | `initial_capital_` | |
| `strategy.losstrades` | var | ✅ Runtime | `count_losstrades()` | |
| `strategy.margin_liquidation_price` | var | ✅ Source host | `PineStrategyHost::margin_liquidation_price()` | Source-level projection over current native position/account facts |
| `strategy.max_contracts_held_all` | var | ✅ Runtime | The largest position after any fill (`max_contracts_held_all()`) | |
| `strategy.max_contracts_held_long` | var | ✅ Runtime | The same for longs (`max_contracts_held_long()`) | |
| `strategy.max_contracts_held_short` | var | ✅ Runtime | The same for shorts (`max_contracts_held_short()`) | |
| `strategy.max_drawdown` | var | ✅ Runtime | `max_drawdown_` | |
| `strategy.max_drawdown_percent` | var | ✅ Runtime | `max_drawdown_percent()` | |
| `strategy.max_runup` | var | ✅ Runtime | `max_runup_` | |
| `strategy.max_runup_percent` | var | ✅ Runtime | `max_runup_percent()` | |
| `strategy.netprofit` | var | ✅ Runtime | `net_profit()` | |
| `strategy.netprofit_percent` | var | ✅ Runtime | `net_profit() / initial_capital_ * 100` | |
| `strategy.openprofit` | var | ✅ Runtime | `open_profit(price)` | |
| `strategy.openprofit_percent` | var | ✅ Runtime | `open_profit(close) / current_equity() * 100` with zero-guard | 2026-06-10: denominator is realized equity per Pine spec (was `initial_capital`) |
| `strategy.opentrades` | var | ✅ Runtime | Position tracking on engine | |
| `strategy.opentrades.capital_held` | var | ✅ Runtime | `open_trades_capital_held()` | |
| `strategy.position_avg_price` | var | ✅ Runtime | `position_entry_price_` | |
| `strategy.position_entry_name` | var | ✅ Runtime | Last entry id in pyramid | |
| `strategy.position_size` | var | ✅ Runtime | `signed_position_size()` | |
| `strategy.wintrades` | var | ✅ Runtime | `count_wintrades()` | |

### Variables — syminfo

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `syminfo.basecurrency` | var | ✅ Runtime | `syminfo_.basecurrency` on `SymInfo` | |
| `syminfo.country` | var | ✅ Runtime | `syminfo_.country` | `na` unless the run supplies it |
| `syminfo.currency` | var | ✅ Runtime | `syminfo_.currency` | |
| `syminfo.current_contract` | var | ✅ Runtime | `get_syminfo_text("current_contract")` | `na` unless the run supplies it; `PF-W1520` notes each read |
| `syminfo.description` | var | ✅ Runtime | `syminfo_.description` | |
| `syminfo.employees` | var | ✅ Runtime | `get_syminfo_metadata("employees")` | As `syminfo.mincontract` |
| `syminfo.expiration_date` | var | ✅ Runtime | `get_syminfo_metadata("expiration_date")` | As `syminfo.mincontract`; a time in milliseconds |
| `syminfo.industry` | var | ✅ Runtime | `get_syminfo_text("industry")` | As `syminfo.current_contract` |
| `syminfo.isin` | var | ✅ Runtime | `get_syminfo_text("isin")` | As `syminfo.current_contract` |
| `syminfo.main_tickerid` | var | ✅ Runtime | `syminfo_.tickerid` of the chart | The chart's full id, also inside a request |
| `syminfo.mincontract` | var | ✅ Runtime | `get_syminfo_metadata("mincontract")` | `na` unless the run supplies it; `PF-W1520` notes each read |
| `syminfo.minmove` | var | ✅ Runtime | `get_syminfo_metadata("minmove")` — `na` unless the run supplies it; `PF-W1520` notes each read | 2.0.0: read `na` in every run before |
| `syminfo.mintick` | var | ✅ Runtime | `syminfo_.mintick` | |
| `syminfo.pointvalue` | var | ✅ Runtime | `syminfo_.pointvalue` | |
| `syminfo.prefix` | var | 🔧 Transpiler | The text of `syminfo_.tickerid` before the `:` | |
| `syminfo.pricescale` | var | ✅ Runtime | `get_syminfo_metadata("pricescale")` — `na` unless the run supplies it; `PF-W1520` notes each read | 2.0.0: read `na` in every run before |
| `syminfo.recommendations_buy` | var | ✅ Runtime | `get_syminfo_metadata("recommendations_buy")` | As `syminfo.mincontract` |
| `syminfo.recommendations_buy_strong` | var | ✅ Runtime | `get_syminfo_metadata("recommendations_buy_strong")` | As `syminfo.mincontract` |
| `syminfo.recommendations_date` | var | ✅ Runtime | `get_syminfo_metadata("recommendations_date")` | As `syminfo.mincontract`; held as a `double` |
| `syminfo.recommendations_hold` | var | ✅ Runtime | `get_syminfo_metadata("recommendations_hold")` | As `syminfo.mincontract` |
| `syminfo.recommendations_sell` | var | ✅ Runtime | `get_syminfo_metadata("recommendations_sell")` | As `syminfo.mincontract` |
| `syminfo.recommendations_sell_strong` | var | ✅ Runtime | `get_syminfo_metadata("recommendations_sell_strong")` | As `syminfo.mincontract` |
| `syminfo.recommendations_total` | var | ✅ Runtime | `get_syminfo_metadata("recommendations_total")` | As `syminfo.mincontract` |
| `syminfo.root` | var | ✅ Runtime | `get_syminfo_text("root")` | As `syminfo.current_contract` |
| `syminfo.sector` | var | ✅ Runtime | `get_syminfo_text("sector")` | As `syminfo.current_contract` |
| `syminfo.session` | var | ✅ Runtime | `syminfo_.session` | |
| `syminfo.shareholders` | var | ✅ Runtime | `get_syminfo_metadata("shareholders")` | As `syminfo.mincontract` |
| `syminfo.shares_outstanding_float` | var | ✅ Runtime | `get_syminfo_metadata("shares_outstanding_float")` | As `syminfo.mincontract` |
| `syminfo.shares_outstanding_total` | var | ✅ Runtime | `get_syminfo_metadata("shares_outstanding_total")` | As `syminfo.mincontract` |
| `syminfo.target_price_average` | var | ✅ Runtime | `get_syminfo_metadata("target_price_average")` | As `syminfo.mincontract` |
| `syminfo.target_price_date` | var | ✅ Runtime | `get_syminfo_metadata("target_price_date")` | As `syminfo.mincontract`; held as a `double` |
| `syminfo.target_price_estimates` | var | ✅ Runtime | `get_syminfo_metadata("target_price_estimates")` | As `syminfo.mincontract` |
| `syminfo.target_price_high` | var | ✅ Runtime | `get_syminfo_metadata("target_price_high")` | As `syminfo.mincontract` |
| `syminfo.target_price_low` | var | ✅ Runtime | `get_syminfo_metadata("target_price_low")` | As `syminfo.mincontract` |
| `syminfo.target_price_median` | var | ✅ Runtime | `get_syminfo_metadata("target_price_median")` | As `syminfo.mincontract` |
| `syminfo.ticker` | var | ✅ Runtime | `syminfo_.ticker` | |
| `syminfo.tickerid` | var | ✅ Runtime | `syminfo_.tickerid` | |
| `syminfo.timezone` | var | ✅ Runtime | `syminfo_.timezone` | The engine's "UTC" (and an empty zone) reads "Etc/UTC", TradingView's spelling (codegen) |
| `syminfo.type` | var | ✅ Runtime | `syminfo_.type` | |
| `syminfo.volumetype` | var | ✅ Runtime | `syminfo_.volumetype` | |

### Variables — ta.* series

> 2026-06-10: a bare `ta.<name>` property read that cannot be bound to a registered call site (and any non-property `ta.<member>` read like `x = ta.rsi` without parentheses) now **rejects loudly** at codegen instead of silently emitting `std::string("<name>")`.

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `ta.accdist` | var | ✅ Runtime | `ta::AccDist` class (`ta_extremes_volume.cpp`) | |
| `ta.iii` | var | ✅ Runtime | `ta::III` class (`ta_extremes_volume.cpp`) | |
| `ta.nvi` | var | ✅ Runtime | `ta::NVI` class (`ta_extremes_volume.cpp`) | |
| `ta.obv` | var | ✅ Runtime | `ta::OBV` class (`ta_extremes_volume.cpp`) | |
| `ta.pvi` | var | ✅ Runtime | `ta::PVI` class (`ta_extremes_volume.cpp`) | |
| `ta.pvt` | var | ✅ Runtime | `ta::PVT` class (`ta_extremes_volume.cpp`) | |
| `ta.tr` | var | ✅ Runtime | `ta::TR(handle_na=false)` class (`ta_volatility_trend.cpp`) | Property form (no args) |
| `ta.vwap` | var | ✅ Runtime | `ta::VWAP` class (`ta_extremes_volume.cpp`) | Single-value daily anchor form |
| `ta.wad` | var | ✅ Runtime | `ta::WAD` class (`ta_extremes_volume.cpp`) | |
| `ta.wvad` | var | ✅ Runtime | `ta::WVAD` class (`ta_extremes_volume.cpp`) | |

### Variables — timeframe

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `timeframe.isdaily` | var | ✅ Runtime | `tf_is_daily(script_tf_)` in `timeframe.hpp` | |
| `timeframe.isdwm` | var | ✅ Runtime | Daily/weekly/monthly predicate derived from helpers | |
| `timeframe.isintraday` | var | ✅ Runtime | `tf_is_intraday(script_tf_)` | |
| `timeframe.isminutes` | var | ✅ Runtime | Intraday and not seconds | |
| `timeframe.ismonthly` | var | ✅ Runtime | `tf_is_monthly(script_tf_)` | |
| `timeframe.isseconds` | var | ✅ Runtime | `tf_is_seconds(script_tf_)` | |
| `timeframe.isticks` | var | 🔧 Transpiler | Constant `false` (there are no charts of ticks) | |
| `timeframe.isweekly` | var | ✅ Runtime | `tf_is_weekly(script_tf_)` | |
| `timeframe.main_period` | var | ✅ Runtime | `main_period()` getter on `BacktestEngine` → returns `script_tf_` | A single day, week or month as in `timeframe.period` |
| `timeframe.multiplier` | var | ✅ Runtime | `tf_multiplier(script_tf_)` | |
| `timeframe.period` | var | ✅ Runtime | `script_tf_` string | The generated code writes a single day, week or month as `"1D"`, `"1W"` or `"1M"`, also where the host or the request says `"D"`, `"W"` or `"M"` |

---

### Constants — adjustment

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `adjustment.dividends` | const | 🔧 Transpiler | A text; an argument of `ticker.new()` | |
| `adjustment.none` | const | 🔧 Transpiler | The same | |
| `adjustment.splits` | const | 🔧 Transpiler | The same | |

### Constants — alert

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `alert.freq_all` | const | ⏭️ Parse-and-skip | Alert frequency; no alert is sent | |
| `alert.freq_once_per_bar` | const | ⏭️ Parse-and-skip | Alert frequency | |
| `alert.freq_once_per_bar_close` | const | ⏭️ Parse-and-skip | Alert frequency | |

### Constants — backadjustment

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `backadjustment.inherit` | const | 🔧 Transpiler | An argument of `ticker.new()` | |
| `backadjustment.off` | const | 🔧 Transpiler | The same | |
| `backadjustment.on` | const | 🔧 Transpiler | The same | |

### Constants — barmerge

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `barmerge.gaps_off` | const | ✅ Runtime | `gaps_on=false` in `SecurityEvalState` | A request also takes a computed value that is fixed for the run |
| `barmerge.gaps_on` | const | ✅ Runtime | `gaps_on=true` in `SecurityEvalState` | The same |
| `barmerge.lookahead_off` | const | ✅ Runtime | `lookahead_on=false` in `SecurityEvalState` | The same |
| `barmerge.lookahead_on` | const | ✅ Runtime | `lookahead_on=true` in `SecurityEvalState` | The same |

### Constants — color

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `color.aqua` | const | ✅ Runtime | `pine_color::aqua` in `color.hpp` | |
| `color.black` | const | ✅ Runtime | `pine_color::black` | |
| `color.blue` | const | ✅ Runtime | `pine_color::blue` | |
| `color.fuchsia` | const | ✅ Runtime | `pine_color::fuchsia` | |
| `color.gray` | const | ✅ Runtime | `pine_color::gray` | |
| `color.green` | const | ✅ Runtime | `pine_color::green` | |
| `color.lime` | const | ✅ Runtime | `pine_color::lime` | |
| `color.maroon` | const | ✅ Runtime | `pine_color::maroon` | |
| `color.navy` | const | ✅ Runtime | `pine_color::navy` | |
| `color.olive` | const | ✅ Runtime | `pine_color::olive` | |
| `color.orange` | const | ✅ Runtime | `pine_color::orange` | |
| `color.purple` | const | ✅ Runtime | `pine_color::purple` | |
| `color.red` | const | ✅ Runtime | `pine_color::red` | |
| `color.silver` | const | ✅ Runtime | `pine_color::silver` | |
| `color.teal` | const | ✅ Runtime | `pine_color::teal` | |
| `color.white` | const | ✅ Runtime | `pine_color::white` | |
| `color.yellow` | const | ✅ Runtime | `pine_color::yellow` | |

### Constants — currency (56 entries)

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `currency.AED` … `currency.ZAR` (56 total) | const | 🔧 Transpiler | Emitted as string constants | The rates between them come from the run |

### Constants — dayofweek

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `dayofweek.friday` | const | 🔧 Transpiler | Integer constant `6` | |
| `dayofweek.monday` | const | 🔧 Transpiler | Integer constant `2` | |
| `dayofweek.saturday` | const | 🔧 Transpiler | Integer constant `7` | |
| `dayofweek.sunday` | const | 🔧 Transpiler | Integer constant `1` | |
| `dayofweek.thursday` | const | 🔧 Transpiler | Integer constant `5` | |
| `dayofweek.tuesday` | const | 🔧 Transpiler | Integer constant `3` | |
| `dayofweek.wednesday` | const | 🔧 Transpiler | Integer constant `4` | |

### Constants — display

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `display.all` | const | ⏭️ Parse-and-skip | Display/rendering const; no backtesting role | |
| `display.data_window` | const | ⏭️ Parse-and-skip | Display/rendering | |
| `display.none` | const | ⏭️ Parse-and-skip | Display/rendering | |
| `display.pane` | const | ⏭️ Parse-and-skip | Display/rendering | |
| `display.pine_screener` | const | ⏭️ Parse-and-skip | Display/rendering | |
| `display.price_scale` | const | ⏭️ Parse-and-skip | Display/rendering | |
| `display.status_line` | const | ⏭️ Parse-and-skip | Display/rendering | |

### Constants — dividends / earnings / splits

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `dividends.gross` | const | 🔧 Transpiler | A text; an argument of `request.dividends()` | |
| `dividends.net` | const | 🔧 Transpiler | The same | |
| `earnings.actual` | const | 🔧 Transpiler | A text; an argument of `request.earnings()` | |
| `earnings.estimate` | const | 🔧 Transpiler | The same | |
| `earnings.standardized` | const | 🔧 Transpiler | The same | |
| `splits.denominator` | const | 🔧 Transpiler | A text; an argument of `request.splits()` | |
| `splits.numerator` | const | 🔧 Transpiler | The same | |

### Constants — extend / font / format / hline

> The constants of every group are values with a type of their own. A script can store them, choose between them and hand them to a function, as on TradingView.

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `extend.both` | const | ⏭️ Parse-and-skip | Drawing style; no runtime | |
| `extend.left` | const | ⏭️ Parse-and-skip | Drawing style | |
| `extend.none` | const | ⏭️ Parse-and-skip | Drawing style | |
| `extend.right` | const | ⏭️ Parse-and-skip | Drawing style | |
| `false` | const | 🔧 Transpiler | C++ `false` | |
| `font.family_default` | const | ⏭️ Parse-and-skip | Rendering const | |
| `font.family_monospace` | const | ⏭️ Parse-and-skip | Rendering const | |
| `format.inherit` | const | 🔧 Transpiler | String constant for display | 2026-06-10: analyzer types all `format.*` reads STRING (matches `std::string` emission) |
| `format.mintick` | const | 🔧 Transpiler | Used by `str.tostring` / `pine_str_tostring` | ✅ runtime for mintick mode; typed STRING |
| `format.percent` | const | 🔧 Transpiler | Used by `str.tostring` | ✅ runtime for percent mode; typed STRING |
| `format.price` | const | 🔧 Transpiler | Display hint | Typed STRING |
| `format.volume` | const | 🔧 Transpiler | Used by `str.tostring` | ✅ runtime for volume mode; typed STRING |
| `hline.style_dashed` | const | ⏭️ Parse-and-skip | Rendering const | |
| `hline.style_dotted` | const | ⏭️ Parse-and-skip | Rendering const | |
| `hline.style_solid` | const | ⏭️ Parse-and-skip | Rendering const | |

### Constants — label.style_* (22 entries)

All 22 `label.style_*` constants are **⏭️ Parse-and-skip** — drawing style constants; no runtime backing.

### Constants — line.style_* (6 entries)

All 6 `line.style_*` constants are **⏭️ Parse-and-skip** — drawing style constants; no runtime backing.

### Constants — location / math / order / plot / position / scale / session / shape / size / strategy

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `location.*` (5 entries) | const | ⏭️ Parse-and-skip | Plotshape placement; no runtime | |
| `math.e` | const | 🔧 Transpiler | `M_E` from `<cmath>` | |
| `math.phi` | const | 🔧 Transpiler | `1.618033988...` inline | |
| `math.pi` | const | 🔧 Transpiler | `M_PI` from `<cmath>` | |
| `math.rphi` | const | 🔧 Transpiler | `0.618033988...` inline | |
| `order.ascending` | const | ✅ Runtime | Used in `PineMatrix::sort` and `array.sort` | |
| `order.descending` | const | ✅ Runtime | Used in `PineMatrix::sort` and `array.sort` | |
| `plot.linestyle_*` (3) | const | ⏭️ Parse-and-skip | Plotting style | |
| `plot.style_*` (12) | const | ⏭️ Parse-and-skip | Plotting style | |
| `position.*` (9) | const | ⏭️ Parse-and-skip | Table/label position; rendering only | |
| `scale.*` (3) | const | ⏭️ Parse-and-skip | Rendering | |
| `session.extended` | const | 🔧 Transpiler | Session string constant | |
| `session.regular` | const | 🔧 Transpiler | Session string constant | |
| `settlement_as_close.on/off/inherit` | const | 🔧 Transpiler | An argument of `ticker.new()` | |
| `shape.*` (12) | const | ⏭️ Parse-and-skip | Plotshape style | |
| `size.*` (6) | const | ⏭️ Parse-and-skip | Label/table size; rendering | |
| `strategy.cash` | const | ✅ Runtime | `QtyType::CASH` enum | |
| `strategy.commission.cash_per_contract` | const | ✅ Runtime | `CommissionType::CASH_PER_CONTRACT` | |
| `strategy.commission.cash_per_order` | const | ✅ Runtime | `CommissionType::CASH_PER_ORDER` | |
| `strategy.commission.percent` | const | ✅ Runtime | `CommissionType::PERCENT` | |
| `strategy.direction.all` | const | ✅ Runtime | Integer `0` to `set_pine_risk_direction` | |
| `strategy.direction.long` | const | ✅ Runtime | Integer `1` to `set_pine_risk_direction` | |
| `strategy.direction.short` | const | ✅ Runtime | Integer `-1` to `set_pine_risk_direction` | |
| `strategy.fixed` | const | ✅ Runtime | `QtyType::FIXED` | |
| `strategy.long` | const | ✅ Runtime | `is_long=true` in order calls | |
| `strategy.oca.cancel` | const | ✅ Runtime | `oca_type=1` | |
| `strategy.oca.none` | const | ✅ Runtime | `oca_type=0` | |
| `strategy.oca.reduce` | const | ✅ Runtime | `oca_type=2` | |
| `strategy.percent_of_equity` | const | ✅ Runtime | `QtyType::PERCENT_OF_EQUITY` | |
| `strategy.short` | const | ✅ Runtime | `is_long=false` in order calls | |
| `text.*` (8) | const | ⏭️ Parse-and-skip | Text rendering; label/table only | |
| `true` | const | 🔧 Transpiler | C++ `true` | |
| `xloc.*` (2) | const | ⏭️ Parse-and-skip | Drawing xloc mode | |
| `yloc.*` (3) | const | ⏭️ Parse-and-skip | Drawing yloc mode | |

---

### Functions — alert / alertcondition

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `alert()` | fn | ⏭️ Parse-and-skip | Parsed; no live alert emission | |
| `alertcondition()` | fn | ⏭️ Parse-and-skip | Parsed; no live alert emission | |

### Functions — array.* (54 entries)

`array.*` functions are **🔧 Transpiler** — emitted against `std::vector<T>` by PineForge's transpiler. No runtime module. `array.new_line/_box/_label/_linefill` hold `drawing.hpp` handles. Selected notes:

| Identifier | Notes |
|---|---|
| `array.new_bool/float/int/string()` | 🔧 Transpiler |
| `array.new_line/box/label/linefill()` | 🔧 Transpiler; `std::vector` of `drawing.hpp` handles |
| `array.new_color/table()` | 🔧 Transpiler; like `array.new<color>()` and `array.new<table>()` |
| `array.new<type>()` | 🔧 Transpiler generic form |
| `array.sort()` / `array.sort_indices()` | 🔧 Transpiler; `std::sort`; `sort` honors the `order` arg (2026-06-10) |
| `array.stdev()` / `array.variance()` | 🔧 Transpiler; honor the optional `biased` arg (population vs n−1 sample) (2026-06-10) |
| `array.join()` | 🔧 Transpiler; handles string elements as well as numeric (2026-06-10) |
| `array.copy()` / `array.slice()` | 🔧 Transpiler; functional form preserves the receiver's element type (was hardcoded `double`) (2026-06-10) |
| `array.size()` | 🔧 Transpiler; emits `(double)v.size()` — Pine types `series int` (known drift, deliberate) |
| `array.from()` | 🔧 Transpiler |

### Functions — barcolor / bgcolor

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `barcolor()` | fn | ⏭️ Parse-and-skip | Rendering; no runtime | |
| `bgcolor()` | fn | ⏭️ Parse-and-skip | Rendering; no runtime | |

### Functions — bool / float / int / string (type-cast functions)

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `bool()` | fn | 🔧 Transpiler | C++ cast | |
| `float()` | fn | 🔧 Transpiler | C++ `static_cast<double>` | |
| `int()` | fn | 🔧 Transpiler | na-propagating lambda: `is_na(x) ? na<int>() : (int)x` | 2026-06-10: Pine `int(na)` → na (was NaN→0 collapse) |
| `string()` | fn | 🔧 Transpiler | `str.tostring` emission path | 2026-06-10: handles bool ("true"/"false"), string passthrough, and numeric (was `std::to_string` numerics-only) |

### Functions — box.* (27 entries)

`new`, the geometry getters and setters, `copy` and `delete` are **✅ Runtime** (the per-type arena in `drawing.hpp`); the visual setters (colour, style, width, text styling) are **⏭️ Parse-and-skip** with a warning.

### Functions — chart.point.* (5 entries)

`new`, `now`, `from_index`, `from_time` and `copy` are **✅ Runtime**: `ChartPoint` aggregates (`drawing.hpp`).

### Functions — color.*

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `color()` | fn | 🔧 Transpiler | Keeps the colour, and `na`; a warning says that nothing is drawn | |
| `color.b()` | fn | ✅ Runtime | `pine_color::b(c)` | |
| `color.from_gradient()` | fn | 🔧 Transpiler | The colour between the two, channel by channel | |
| `color.g()` | fn | ✅ Runtime | `pine_color::g(c)` | |
| `color.new()` | fn | ✅ Runtime | `pine_color::new_color(c, transp)` | |
| `color.r()` | fn | ✅ Runtime | `pine_color::r(c)` | |
| `color.rgb()` | fn | 🔧 Transpiler | ARGB assembly inline | |
| `color.t()` | fn | ✅ Runtime | `pine_color::t(c)` | |

### Functions — dayofmonth / dayofweek / hour / minute / month / second / weekofyear / year (function forms, `fn(time[, timezone])`)

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `dayofmonth()` | fn | 🔧 Transpiler | `pine_<field>(ts, tz)` in `session_time.hpp` — the same engine helper as the bare-variable form, so the two cannot drift | 1-arg form defaults tz to `syminfo_.timezone` per Pine spec; optional 2-arg tz honored |
| `dayofweek()` | fn | 🔧 Transpiler | Same | |
| `hour()` | fn | 🔧 Transpiler | Same | |
| `minute()` | fn | 🔧 Transpiler | Same | |
| `month()` | fn | 🔧 Transpiler | Same | |
| `second()` | fn | 🔧 Transpiler | Same | |
| `weekofyear()` | fn | 🔧 Transpiler | Same | |
| `year()` | fn | 🔧 Transpiler | Same | |

### Functions — fill / fixnan / hline / indicator / library

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `fill()` | fn | ⏭️ Parse-and-skip | Drawing fill; no runtime | |
| `fixnan()` | fn | 🔧 Transpiler | Emitted inline: `is_na(x) ? prev : x` | |
| `hline()` | fn | ⏭️ Parse-and-skip | Rendering; no runtime | |
| `indicator()` | fn | ❌ Unsupported | Hard-reject in `support_checker` (`_visit_StrategyDecl`: only `strategy(...)` accepted) | Strategy-only engine |
| `library()` | fn | ❌ Unsupported | Library system not implemented | |

### Functions — footprint.* (9 entries)

All **❌ Unsupported** but one (`UNSUPPORTED_NAMESPACES` in `support_checker.py`): a footprint needs single trades, which the engine does not consume. `delta()` (`footprint.delta(fp)`) is read, of a footprint that another symbol's `request.security` returns, from a column of that symbol's bars; every other member is refused by name.

### Functions — input.*

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `input()` | fn | ✅ Runtime | `get_input_*()` typed getters on engine | |
| `input.bool()` | fn | ✅ Runtime | `get_input_bool()` | |
| `input.color()` | fn | ✅ Runtime | `get_input_int64()` with packed-ARGB defval (`0xAARRGGBB` overflows int32) | Defval must be `color.<const>`, a literal such as `#ff0000`, `color.new(...)` or `color.rgb(...)`, also under a name — others reject |
| `input.enum()` | fn | ✅ Runtime | `get_input_int()` with enum table | |
| `input.float()` | fn | ✅ Runtime | `get_input_double()` | |
| `input.int()` | fn | ✅ Runtime | `get_input_int()` | |
| `input.price()` | fn | ✅ Runtime | `get_input_double()` | |
| `input.session()` | fn | ✅ Runtime | `get_input_string()` | |
| `input.source()` | fn | ✅ Runtime | `get_input_source("title", _src_<field>_)[0]` — engine returns the (optionally overridden) native source series | Defval must be a native chart series (open/high/low/close/volume/hl2/hlc3/ohlc4/hlcc4); others reject loudly |
| `input.string()` | fn | ✅ Runtime | `get_input_string()` | |
| `input.symbol()` | fn | ✅ Runtime | `get_input_string()` | |
| `input.text_area()` | fn | ✅ Runtime | `get_input_string()` | |
| `input.time()` | fn | ✅ Runtime | `get_input_int64()` | Pine v6 returns `series int` Unix-ms; int32 getter overflowed (fixed 2026-05-29, engine#22 + codegen#15) |
| `input.timeframe()` | fn | ✅ Runtime | `get_input_string()` | |

> Note: UI metadata (`group`, `tooltip`, `confirm`, `options`, `min/max/step`) has no runtime backing — all inputs arrive as strings in the injection map.

### Functions — label.* (20 entries)

`new`, the geometry getters and setters, `copy` and `delete` are **✅ Runtime** (the per-type arena in `drawing.hpp`); the visual setters (colour, style, width, text styling) are **⏭️ Parse-and-skip** with a warning.

### Functions — line.* (20 entries)

`new`, the geometry getters and setters, `copy` and `delete` are **✅ Runtime** (the per-type arena in `drawing.hpp`); the visual setters (colour, style, width, text styling) are **⏭️ Parse-and-skip** with a warning.

### Functions — linefill.* (5 entries)

`new`, the geometry getters and setters, `copy` and `delete` are **✅ Runtime** (the per-type arena in `drawing.hpp`); the visual setters (colour, style, width, text styling) are **⏭️ Parse-and-skip** with a warning.

### Functions — log.*

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `log.error()` | fn | ✅ Runtime | `pine_log_error()` in `log.hpp` | |
| `log.info()` | fn | ✅ Runtime | `pine_log_info()` in `log.hpp` | |
| `log.warning()` | fn | ✅ Runtime | `pine_log_warning()` in `log.hpp` | |

### Functions — map.* (11 entries)

End-to-end status is **✅ Runtime** within the transpiler's explicit supported
boundary. Generated strategies call `PineMap<K,V>` in `map.hpp`, including null
map IDs, alias-preserving assignment, explicit container copy, insertion
ordering, typed missing results, `put_all`, a per-map pair limit
(50,000 by default, as on TradingView; a setting changes it), pair loops,
and primitive-value snapshot/restore. Codegen propagates supported map types
through variables, UDT fields, parameters, returns, wrappers, and `na`, while
preserving once-only receiver/key/value evaluation. It refuses a map whose values are arrays, maps
or matrices; a matrix of maps; a function that reads an earlier value of an untyped parameter and
gets a map in one call and something else in another; and a map's earlier value in a request that
can't run the script's lines on its own bars. ✅ here is not a claim that those are supported.

### Functions — math.*

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `math.abs()` | fn | 🔧 Transpiler | `std::abs()` / `std::fabs()` | |
| `math.acos()` | fn | 🔧 Transpiler | `pine_acos()` in `source/pine_math.hpp` | To the last digit as on TradingView |
| `math.asin()` | fn | 🔧 Transpiler | `pine_asin()` in `source/pine_math.hpp` | To the last digit as on TradingView |
| `math.atan()` | fn | 🔧 Transpiler | `pine_atan()` in `source/pine_math.hpp` | To the last digit as on TradingView |
| `math.avg()` | fn | 🔧 Transpiler | Inline mean of variadic args | |
| `math.ceil()` | fn | 🔧 Transpiler | `std::ceil()` | |
| `math.cos()` | fn | 🔧 Transpiler | `pine_cos()` in `source/pine_math.hpp` | The double nearest to the exact value, as on TradingView |
| `math.exp()` | fn | 🔧 Transpiler | `std::exp()` | |
| `math.floor()` | fn | 🔧 Transpiler | `std::floor()` | |
| `math.log()` | fn | 🔧 Transpiler | `std::log()` | |
| `math.log10()` | fn | 🔧 Transpiler | `pine_log10()` in `source/pine_math.hpp` | To the last digit as on TradingView |
| `math.max()` | fn | 🔧 Transpiler | Variadic max inline | |
| `math.min()` | fn | 🔧 Transpiler | Variadic min inline | |
| `math.pow()` | fn | 🔧 Transpiler | `std::pow()` | |
| `math.random()` | fn | ✅ Runtime | `math::RandomStream` in `math.hpp` (with a seed, TradingView's numbers) | |
| `math.round()` | fn | 🔧 Transpiler | `std::round()` | |
| `math.round_to_mintick()` | fn | ✅ Runtime | `round_to_mintick()` on `BacktestEngine` | 2026-06-10: codegen now actually calls the guarded engine method (NaN / `mintick<=0` safe); previously inlined an unguarded `std::round` |
| `math.sign()` | fn | 🔧 Transpiler | Inline signum | |
| `math.sin()` | fn | 🔧 Transpiler | `std::sin()` | |
| `math.sqrt()` | fn | 🔧 Transpiler | `std::sqrt()` | |
| `math.sum()` | fn | ✅ Runtime | `math::Sum` class (`math.cpp`) | |
| `math.tan()` | fn | 🔧 Transpiler | `pine_tan()` in `source/pine_math.hpp` | The double nearest to the exact value, as on TradingView |
| `math.todegrees()` | fn | 🔧 Transpiler | `x * 180.0 / M_PI` | |
| `math.toradians()` | fn | 🔧 Transpiler | `x * M_PI / 180.0` | |

### Functions — matrix.* (44 entries)

All **✅ Runtime** — backed by `PineMatrix` (`matrix.hpp` / `matrix.cpp`) for float matrices, and `PineGenericMatrix<T>` (`generic_matrix.hpp`) for every other type that an array holds. Numeric methods (`det`, `inv`, `pinv`, `eigenvalues`, etc.) take a matrix of `float` or of `int`; one of another type is refused.

| Identifier | Notes |
|---|---|
| `matrix.new<type>()` | ✅ Runtime; `<float>` → `PineMatrix`, other types → `PineGenericMatrix<T>` |
| `matrix.det()` / `matrix.inv()` / `matrix.pinv()` / `matrix.eigenvalues()` / `matrix.eigenvectors()` | ✅ Runtime, for a matrix of `float` or of `int` |
| `matrix.kron()` | ✅ Runtime |
| All structural ops (add_row, remove_row, reshape, transpose, etc.) | ✅ Runtime |

### Functions — max_bars_back / na / nz

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `max_bars_back()` | fn | 🔧 Transpiler | Sizes the `Series<T>` ring buffers to the requested depth (`Series<T>(int max_len)`) | |
| `na()` | fn | ✅ Runtime | `na<T>()` in `na.hpp` | |
| `nz()` | fn | 🔧 Transpiler | `is_na(x) ? 0.0 : x` inline | |

### Functions — plot / plotarrow / plotbar / plotcandle / plotchar / plotshape

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `plot()` | fn | ⏭️ Parse-and-skip | Compiles; no visual output | |
| `plotarrow()` | fn | ⏭️ Parse-and-skip | Compiles; no visual output | |
| `plotbar()` | fn | ⏭️ Parse-and-skip | Compiles; no visual output | |
| `plotcandle()` | fn | ⏭️ Parse-and-skip | Compiles; no visual output | |
| `plotchar()` | fn | ⏭️ Parse-and-skip | Compiles; no visual output | |
| `plotshape()` | fn | ⏭️ Parse-and-skip | Compiles; no visual output | |

### Functions — polyline.*

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `polyline.delete()` | fn | 🔧 Transpiler | Ends the handle | |
| `polyline.new()` | fn | 🔧 Transpiler | Makes a handle | Nothing is drawn |

### Functions — request.*

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `request.currency_rate()` | fn | ✅ Runtime | The rates of the pair that the run hands in (`strategy_set_currency_rate_series`) | Without one the run stops, or the value is `na` with `ignore_invalid_currency = true` |
| `request.dividends()` | fn | ✅ Runtime | The recorded answers that the run hands in by request key (`strategy_set_recorded_series`) | Without them as under ⚠️ |
| `request.earnings()` | fn | ✅ Runtime | The same | The same |
| `request.economic()` | fn | ⚠️ No data | There is no way to hand it in | |
| `request.financial()` | fn | ✅ Runtime | The recorded answers that the run hands in by request key (`strategy_set_recorded_series`) | Without them as under ⚠️ |
| `request.footprint()` | fn | ⚠️ No data | `delta()` of a footprint that is another symbol's whole `request.security` expression reads a column of that symbol's bars | TradingView's delta depends on the chart range |
| `request.quandl()` | fn | ⚠️ No data | There is no way to hand it in | TradingView no longer serves it |
| `request.security()` | fn | ✅ Runtime | `SecurityEvalState` + full TF aggregation machinery | Same-symbol MTF + higher-TF aggregation; another symbol's installed bars (`strategy_set_symbol_feed`) |
| `request.security_lower_tf()` | fn | ✅ Runtime | The handed-in bars inside each chart bar (`publish_lower_tf_range`) | Empty array without bars that fine; another symbol's installed bars |
| `request.seed()` | fn | ⚠️ No data | There is no way to hand it in | The series of other users lie on TradingView |
| `request.splits()` | fn | ✅ Runtime | The recorded answers that the run hands in by request key (`strategy_set_recorded_series`) | Without them as under ⚠️ |

### Functions — runtime.error

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `runtime.error()` | fn | ✅ Runtime | `pine_runtime_error()` in `log.hpp` (throws) | |

### Functions — str.*

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `str.contains()` | fn | 🔧 Transpiler | `std::string::find` | |
| `str.endswith()` | fn | 🔧 Transpiler | `std::string::ends_with` or substr compare | |
| `str.format()` | fn | ✅ Runtime | `pine_str_format()` in `str_utils.hpp` | |
| `str.format_time()` | fn | ✅ Runtime | `pine_str_format_time()` in `str_utils.hpp` | The pattern letters of Java's `SimpleDateFormat` (`GyYMLwWDdFEuaHkKhmsSzZX`), with English names and weeks that begin on Sunday. A span in single quotes and every sign that is no letter stand as they are; any other letter and an unmatched quote stop the run. |
| `str.length()` | fn | 🔧 Transpiler | `std::string::size()` | |
| `str.lower()` | fn | 🔧 Transpiler | `std::tolower` transform | |
| `str.match()` | fn | ✅ Runtime | `pine_str_match()` — regex match | |
| `str.pos()` | fn | 🔧 Transpiler | `std::string::find` | |
| `str.repeat()` | fn | 🔧 Transpiler | Loop concat | |
| `str.replace()` | fn | 🔧 Transpiler | `std::string::replace`; 4-arg `occurrence` form via inline lambda | 2026-06-10: honors the 4th `occurrence` arg (0-based per Pine; out-of-range/negative → original string) |
| `str.replace_all()` | fn | 🔧 Transpiler | Loop replace | |
| `str.split()` | fn | ✅ Runtime | `pine_str_split()` in `str_utils.hpp` | |
| `str.startswith()` | fn | 🔧 Transpiler | `std::string::starts_with` | |
| `str.substring()` | fn | 🔧 Transpiler | `std::string::substr` | |
| `str.tonumber()` | fn | 🔧 Transpiler | `std::stod` with catch | |
| `str.tostring()` | fn | ✅ Runtime | `pine_str_tostring()` in `str_utils.hpp` | |
| `str.trim()` | fn | 🔧 Transpiler | Whitespace strip inline | |
| `str.upper()` | fn | 🔧 Transpiler | `std::toupper` transform | |

### Functions — strategy.*

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `strategy()` | fn | ✅ Runtime | `BacktestEngine` constructor + `StrategyOverrides` | |
| `strategy.cancel()` | fn | ✅ Runtime | `strategy_cancel()` | |
| `strategy.cancel_all()` | fn | ✅ Runtime | `strategy_cancel_all()` | |
| `strategy.close()` | fn | ✅ Runtime | `strategy_close()` | `immediately = true` fills at the bar's close, and no `calc_on_order_fills` recalculation follows it (`tests/test_coof_immediate_close_final_tapes.cpp`) |
| `strategy.close_all()` | fn | ✅ Runtime | `strategy_close_all()` | As `strategy.close()` |
| `strategy.closedtrades.commission()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.entry_bar_index()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.entry_comment()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.entry_id()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.entry_price()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.entry_time()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.exit_bar_index()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.exit_comment()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.exit_id()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.exit_price()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.exit_time()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.max_drawdown()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.max_drawdown_percent()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.max_runup()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.max_runup_percent()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.profit()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.profit_percent()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.closedtrades.size()` | fn | ✅ Runtime | Trade accessor | |
| `strategy.convert_to_account()` | fn | ✅ Runtime | The rate that the run was given for the pair (`strategy_set_currency_rate_series`, `currency_rates` in the `--syminfo` file) | `na` before the pair's first point. If no rate was handed in at all, the amount comes back unchanged, with a warning |
| `strategy.convert_to_symbol()` | fn | ✅ Runtime | The same rate, in the other direction | The same |
| `strategy.default_entry_qty()` | fn | ✅ Runtime | `default_entry_qty(fill_price)`: the default size of an order at that price | |
| `strategy.entry()` | fn | ✅ Runtime | `strategy_entry()` — full OCA/pyramid/deferred-flip | |
| `strategy.exit()` | fn | ✅ Runtime | `strategy_exit()` — trail/limit/stop exits | |
| `strategy.opentrades.commission()` | fn | ✅ Runtime | Open-trade accessor | |
| `strategy.opentrades.entry_bar_index()` | fn | ✅ Runtime | Open-trade accessor | |
| `strategy.opentrades.entry_comment()` | fn | ✅ Runtime | Open-trade accessor | |
| `strategy.opentrades.entry_id()` | fn | ✅ Runtime | Open-trade accessor | |
| `strategy.opentrades.entry_price()` | fn | ✅ Runtime | Open-trade accessor | |
| `strategy.opentrades.entry_time()` | fn | ✅ Runtime | Open-trade accessor | |
| `strategy.opentrades.max_drawdown()` | fn | ✅ Runtime | Open-trade accessor | |
| `strategy.opentrades.max_drawdown_percent()` | fn | ✅ Runtime | Open-trade accessor | |
| `strategy.opentrades.max_runup()` | fn | ✅ Runtime | Open-trade accessor | |
| `strategy.opentrades.max_runup_percent()` | fn | ✅ Runtime | Open-trade accessor | |
| `strategy.opentrades.profit()` | fn | ✅ Runtime | Open-trade accessor | |
| `strategy.opentrades.profit_percent()` | fn | ✅ Runtime | Open-trade accessor | |
| `strategy.opentrades.size()` | fn | ✅ Runtime | Open-trade accessor | |
| `strategy.order()` | fn | ✅ Runtime | `strategy_order()` — raw pending order | |
| `strategy.risk.allow_entry_in()` | fn | ✅ Runtime | `PineStrategyHost::set_pine_risk_direction` | |
| `strategy.risk.max_cons_loss_days()` | fn | ✅ Runtime | `PineStrategyHost::set_pine_risk_max_cons_loss_days` | |
| `strategy.risk.max_drawdown()` | fn | ✅ Runtime | `PineStrategyHost::set_pine_risk_max_drawdown` | |
| `strategy.risk.max_intraday_filled_orders()` | fn | ✅ Runtime | `PineStrategyHost::set_pine_risk_max_intraday_filled_orders` | |
| `strategy.risk.max_intraday_loss()` | fn | ✅ Runtime | `PineStrategyHost::set_pine_risk_max_intraday_loss` | |
| `strategy.risk.max_position_size()` | fn | ✅ Runtime | `PineStrategyHost::set_pine_risk_max_position_size` | |

### Functions — syminfo.prefix / syminfo.ticker (function forms)

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `syminfo.prefix()` | fn | ✅ Runtime | `source::ticker_id_prefix` of its argument | |
| `syminfo.ticker()` | fn | ✅ Runtime | `source::ticker_id_ticker` of its argument | |

### Functions — ta.*

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `ta.alma()` | fn | ✅ Runtime | `ta::ALMA` class | `floor` is the fourth constructor argument, `ALMA(length, offset, sigma, floor)` (the technical-indicator corrections) |
| `ta.atr()` | fn | ✅ Runtime | `ta::ATR` class | |
| `ta.barssince()` | fn | ✅ Runtime | `ta::BarsSince` class | |
| `ta.bb()` | fn | ✅ Runtime | `ta::BB` class | |
| `ta.bbw()` | fn | ✅ Runtime | `ta::BBW` class | |
| `ta.cci()` | fn | ✅ Runtime | `ta::CCI` class | |
| `ta.change()` | fn | ✅ Runtime | `ta::Change` class (bool inputs cast by transpiler) | |
| `ta.cmo()` | fn | ✅ Runtime | `ta::CMO` class | |
| `ta.cog()` | fn | ✅ Runtime | `ta::COG` class | |
| `ta.correlation()` | fn | ✅ Runtime | `ta::Correlation` class | |
| `ta.cross()` | fn | ✅ Runtime | `ta::Cross` class (skip-tie state) | |
| `ta.crossover()` | fn | ✅ Runtime | `ta::Crossover` class | |
| `ta.crossunder()` | fn | ✅ Runtime | `ta::Crossunder` class | |
| `ta.cum()` | fn | ✅ Runtime | `ta::Cum` class | |
| `ta.dev()` | fn | ✅ Runtime | `ta::Dev` class (mean absolute deviation) | |
| `ta.dmi()` | fn | ✅ Runtime | `ta::DMI` class | |
| `ta.ema()` | fn | ✅ Runtime | `ta::EMA` class | |
| `ta.falling()` | fn | ✅ Runtime | `ta::Falling` class | |
| `ta.highest()` | fn | ✅ Runtime | `ta::Highest` class | Highest of the last `length` present inputs at this call site. An `na` input leaves the window intact. Returns `na` while `bar_index < length - 1` or the window is empty; otherwise it uses the available values (measured on TradingView with owned scripts on 2026-12-03). |
| `ta.highestbars()` | fn | ✅ Runtime | `ta::HighestBars` class | Uses the `ta.highest()` call window and warmup. The offset is the newest winning call's chart bar minus the current chart bar, including skipped bars; a current high has offset zero, without a sign (measured on TradingView with owned scripts on 2026-12-03 and 2026-12-26). |
| `ta.hma()` | fn | ✅ Runtime | `ta::HMA` class | |
| `ta.kc()` | fn | ✅ Runtime | `ta::KC` class | middle band = `ta::EMA` of the source on every bar (first bar included); bands na until the range EMA has a value; `useTrueRange` is the third constructor argument, `KC(length, mult, use_true_range)` (the technical-indicator corrections) |
| `ta.kcw()` | fn | ✅ Runtime | `ta::KCW` class | `useTrueRange` is the third constructor argument, `KCW(length, mult, use_true_range)` (the technical-indicator corrections) |
| `ta.linreg()` | fn | ✅ Runtime | `ta::Linreg` class | |
| `ta.lowest()` | fn | ✅ Runtime | `ta::Lowest` class | Lowest of the last `length` present inputs at this call site. An `na` input leaves the window intact. Returns `na` while `bar_index < length - 1` or the window is empty; otherwise it uses the available values (measured on TradingView with owned scripts on 2026-12-03). |
| `ta.lowestbars()` | fn | ✅ Runtime | `ta::LowestBars` class | Uses the `ta.lowest()` call window and warmup. The offset is the newest winning call's chart bar minus the current chart bar, including skipped bars; a current low has offset zero, without a sign (measured on TradingView with owned scripts on 2026-12-03 and 2026-12-26). |
| `ta.macd()` | fn | ✅ Runtime | `ta::MACD` class | |
| `ta.max()` | fn | ✅ Runtime | `ta::AllTimeMax` class | Single-arg form only |
| `ta.median()` | fn | ✅ Runtime | `ta::Median` class | |
| `ta.mfi()` | fn | ✅ Runtime | `ta::MFI` class | |
| `ta.min()` | fn | ✅ Runtime | `ta::AllTimeMin` class | Single-arg form only |
| `ta.mode()` | fn | ✅ Runtime | `ta::Mode` class | |
| `ta.mom()` | fn | ✅ Runtime | `ta::Mom` class | |
| `ta.percentile_linear_interpolation()` | fn | ✅ Runtime | `ta::PercentileLinearInterpolation` class | |
| `ta.percentile_nearest_rank()` | fn | ✅ Runtime | `ta::PercentileNearestRank` class | |
| `ta.percentrank()` | fn | ✅ Runtime | `ta::PercentRank` class | |
| `ta.pivot_point_levels()` | fn | ✅ Runtime | Free function `ta::pivot_point_levels(method, high, low, close)`; with `anchor` / `developing`: `ta::PivotPointLevels` class | Free function: Traditional / Fibonacci / Classic / Camarilla equal `PivotPointLevels`; Woodie and DM throw there, because it gets no opening prices; `ta::pivot_point_levels(method, open, high, low, close, next_open)` computes every type as `PivotPointLevels` does (the source arithmetic correction). `PivotPointLevels::compute(type, anchor, developing, open, high, low, close)` accumulates the anchored period, held or developing; Woodie + developing throws (the technical-indicator corrections) |
| `ta.pivothigh()` | fn | ✅ Runtime | `ta::PivotHigh` class | |
| `ta.pivotlow()` | fn | ✅ Runtime | `ta::PivotLow` class | |
| `ta.range()` | fn | ✅ Runtime | `ta::Range` class | |
| `ta.rci()` | fn | ✅ Runtime | `ta::RCI` class | Returns `na` when all values in a full window of length 2 or more are equal. |
| `ta.rising()` | fn | ✅ Runtime | `ta::Rising` class | |
| `ta.rma()` | fn | ✅ Runtime | `ta::RMA` class | |
| `ta.roc()` | fn | ✅ Runtime | `ta::ROC` class | |
| `ta.rsi()` | fn | ✅ Runtime | `source::PineRsi` class | 100 when the average loss is at most 0.0000000001, and otherwise 0 when the average gain is (recorded on TradingView on 2026-12-13). The C++ class `ta::RSI` has no such limit: it gives 100 when the average loss is exactly 0. |
| `ta.sar()` | fn | ✅ Runtime | `ta::SAR` class | |
| `ta.sma()` | fn | ✅ Runtime | `ta::SMA` class | |
| `ta.stdev()` | fn | ✅ Runtime | `ta::StdDev` class | |
| `ta.stoch()` | fn | ✅ Runtime | `ta::Stoch` class | %K only; %D is explicit Pine |
| `ta.supertrend()` | fn | ✅ Runtime | `ta::Supertrend` class | |
| `ta.swma()` | fn | ✅ Runtime | `ta::SWMA` class | |
| `ta.tr()` | fn | ✅ Runtime | `ta::TR(handle_na)` class | |
| `ta.tsi()` | fn | ✅ Runtime | `ta::TSI` class | |
| `ta.valuewhen()` | fn | ✅ Runtime | `ta::ValueWhen` class | |
| `ta.variance()` | fn | ✅ Runtime | `ta::Variance` class | |
| `ta.vwap()` | fn | ✅ Runtime | `ta::VWAP` (single value) + `ta::VWAPBands` 3-tuple class (`VWAPBandsResult{vwap,upper,lower}`); any anchor other than the session day: `ta::AnchoredVWAP` + `ta::AnchoredVWAPBands` | Both overloads supported, also `(src, anchor, stdev_mult)` with its bands. `AnchoredVWAP::compute(src, volume, anchor)` restarts on each bar the anchor is true and is na until the first |
| `ta.vwma()` | fn | ✅ Runtime | `ta::VWMA` class | |
| `ta.wma()` | fn | ✅ Runtime | `ta::WMA` class | |
| `ta.wpr()` | fn | ✅ Runtime | `ta::WPR` class | |

### Functions — table.* (20 entries)

All **⏭️ Parse-and-skip** — table drawing methods; no runtime backing. Where a script asks which tables stand, as with `table.all`, the generated code follows the calls that make, move or delete one.

### Functions — ticker.*

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `ticker.heikinashi()` | fn | ✅ Runtime | The chart's own symbol only: the Pine host applies the Heikin-Ashi candle inside the same-symbol `request.security` eval; another symbol's is refused | |
| `ticker.inherit()` | fn | 🔧 Transpiler | Its `symbol`, with the Heikin-Ashi candles of `from_tickerid` where that asks for them | |
| `ticker.kagi()` | fn | ⚠️ No data | PineForge builds no bars of this type of chart | |
| `ticker.linebreak()` | fn | ⚠️ No data | The same | |
| `ticker.modify()` | fn | 🔧 Transpiler | The chart's own id as it is | Another symbol, or one of the four data settings: ⚠️ No data |
| `ticker.new()` | fn | 🔧 Transpiler | The id of its prefix and its ticker | |
| `ticker.pointfigure()` | fn | ⚠️ No data | PineForge builds no bars of this type of chart | |
| `ticker.renko()` | fn | ⚠️ No data | The same | |
| `ticker.standard()` | fn | 🔧 Transpiler | The symbol of its argument, without data settings: `source::ticker_id_symbol` | |

### Functions — time / time_close / timeframe.* / timestamp

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `time()` | fn | ✅ Runtime | `pine_time(bar_ms, tf, session, tz, chart_tf)` in `session_time.hpp`; with `bars_back` / `timeframe_bars_back`, `PineStrategyHost::pine_time_offset` | Another bar's time reads the bars the chart's history holds, the session calendar past them (`tests/test_time_bars_back_tapes.cpp`); where the run holds TradingView's calendar for the symbol (`PineStrategyHost::set_symbol_calendar`), the chart bars ahead on an intraday or 1D chart, a timeframe's bars stepped either way and a day's open and close are the calendar's (`tests/test_symbol_calendar_tapes.cpp`); a run that lists its days off counts the bars that its data lack by the usual hours and those days (`tests/test_one_list_of_days.cpp`) |
| `time_close()` | fn | ✅ Runtime | `pine_time_close(...)` in `session_time.hpp`; with `bars_back` / `timeframe_bars_back`, `PineStrategyHost::pine_time_offset` | As `time()` |
| `timeframe.change()` | fn | ✅ Runtime | `PineStrategyHost::tf_change`, the class-scope call generated code makes; it compares days, weeks and months itself, and a timeframe within a day goes on to `tf_change(prev_ms, curr_ms, tf, tz, session)` in `timeframe.hpp` | A day, or several (`"2D"`, `"3D"`, …), changes where `time(tf)` shows a new opening, so a bar outside the hours begins nothing (`tests/test_change_where_time_opens.cpp`). Behind a bar that came after an early close the next day begins without a change of `"D"` (`tests/test_bars_behind_an_early_close.cpp`). N-day periods are TradingView's, N trading dates counted from the year's first, the partition an N-day `request.security` reads (`tests/test_n_day_chart_timeframe.cpp`). Several weeks (`"2W"`, …) are counted from each year's first Monday, several months (`"3M"`, …) from each January, as `time()` and requests count them (`tests/test_counted_weeks.cpp`) |
| `timeframe.from_seconds()` | fn | 🔧 Transpiler | Computed in the generated code | Rounds up: to 1, 5, 10, 15 or 30 seconds, then to whole minutes, and from one day on to whole days. A whole number of weeks or months stays in that unit; 365 days and more are `"12M"` |
| `timeframe.in_seconds()` | fn | ✅ Runtime | `tf_to_seconds(tf)` | A text that is no timeframe, such as `"4H"`, stops the run, as in `time()`, `time_close()`, `timeframe.change()` and the two `request.security` functions |
| `timestamp()` | fn | 🔧 Transpiler | Numeric form inline; a date text made of constants is read when the script is converted, any other while it runs | Year, month and day are required. ISO 8601 and "DD MMM YYYY" are read, GMT+0 without a time zone; the form with a time zone in front is taken |

### Functions — volume_row.* (8 entries)

All **❌ Unsupported** — hard-reject via `UNSUPPORTED_NAMESPACES` (`support_checker.py`), same reason as `footprint.*`.

### Keywords

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `and` | kw | 🔧 Transpiler | C++ `&&` | |
| `enum` | kw | 🔧 Transpiler | C++ enum + `pine_enum_str_at` | |
| `export` | kw | ❌ Unsupported | A strategy exports nothing | A library that a strategy imports can have it |
| `for` | kw | 🔧 Transpiler | C++ `for` | |
| `for...in` | kw | 🔧 Transpiler | Range-based for | |
| `if` | kw | 🔧 Transpiler | C++ `if` | |
| `import` | kw | 🔧 Transpiler | The library source handed to `transpile(..., libraries=...)` is inlined; a built-in namespace import naming only built-ins is a no-op | |
| `method` | kw | 🔧 Transpiler | UDT method generation | |
| `not` | kw | 🔧 Transpiler | C++ `!` | |
| `or` | kw | 🔧 Transpiler | C++ `||` | |
| `switch` | kw | 🔧 Transpiler | C++ `switch` | |
| `type` | kw | 🔧 Transpiler | UDT struct generation | |
| `var` | kw | 🔧 Transpiler | Persistent variable (static in on_bar) | |
| `varip` | kw | 🔧 Transpiler | Keeps its value where a bar is calculated more than once and a `var` goes back | |
| `while` | kw | 🔧 Transpiler | C++ `while` | |

### Operators

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `-` | op | 🔧 Transpiler | C++ `-` | |
| `-=` | op | 🔧 Transpiler | C++ `-=` | |
| `:=` | op | 🔧 Transpiler | Assignment | |
| `!=` | op | 🔧 Transpiler | C++ `!=` | |
| `?:` | op | 🔧 Transpiler | C++ ternary | |
| `[]` | op | ✅ Runtime | `Series<T>::operator[](k)` | |
| `*` | op | 🔧 Transpiler | C++ `*` | |
| `*=` | op | 🔧 Transpiler | C++ `*=` | |
| `/` | op | 🔧 Transpiler | Always-float division `(double)a / (double)b` (Pine v6 breaking change) | |
| `/=` | op | 🔧 Transpiler | Lowers to always-float division, matching `/` | 2026-06-10: was raw C++ `/=` (integer division on int operands) |
| `%` | op | 🔧 Transpiler | `std::fmod((double)a, (double)b)` | |
| `%=` | op | 🔧 Transpiler | Lowers to `std::fmod`, matching `%` | 2026-06-10: was raw C++ `%=` (integer modulo; doesn't compile for doubles) |
| `+` | op | 🔧 Transpiler | C++ `+` | |
| `+=` | op | 🔧 Transpiler | C++ `+=` | |
| `<` | op | 🔧 Transpiler | C++ `<` | |
| `<=` | op | 🔧 Transpiler | C++ `<=` | |
| `=` | op | 🔧 Transpiler | C++ `=` | |
| `==` | op | 🔧 Transpiler | C++ `==` | |
| `=>` | op | 🔧 Transpiler | Arrow syntax (function body) | |
| `>` | op | 🔧 Transpiler | C++ `>` | |
| `>=` | op | 🔧 Transpiler | C++ `>=` | |

### Annotations

| Identifier | Kind | Status | Backing | Notes |
|---|---|---|---|---|
| `@description` | anno | 🔧 Transpiler | Doc comment; transpiler reads, no runtime effect | |
| `@enum` | anno | 🔧 Transpiler | Doc comment | |
| `@field` | anno | 🔧 Transpiler | Doc comment | |
| `@function` | anno | 🔧 Transpiler | Doc comment | |
| `@param` | anno | 🔧 Transpiler | Doc comment | |
| `@returns` | anno | 🔧 Transpiler | Doc comment | |
| `@strategy_alert_message` | anno | ⏭️ Parse-and-skip | Alert template; no runtime | |
| `@type` | anno | 🔧 Transpiler | Doc comment | |
| `@variable` | anno | 🔧 Transpiler | Doc comment | |
| `@version=` | anno | 🔧 Transpiler | Version declaration read by transpiler | |

---

## Notes on some groups

### Requests for outside data

`request.financial()`, `request.dividends()`, `request.earnings()` and `request.splits()` read the recorded answers that the run hands in under the key of the request (`strategy_set_recorded_series`; `scripts/run_strategy.py` installs them from `PINEFORGE_REQUESTS_ROOT`). `request.economic()`, `request.quandl()` and `request.seed()` have no such series. A value that only reaches plots, alerts, tables or logs reads `na`. Where one without data can reach a trade, the run stops where it is read.

`request.currency_rate()`, a request with `currency =` and the two conversions of `strategy` read the rates that the run hands in for a pair of currencies: [configuration](pages/configuration.md), "Rates between any two currencies".

### Facts about the symbol

`syminfo.root`, `current_contract`, `isin`, `sector` and `industry` are texts of the run's record of the symbol, and `expiration_date`, `mincontract`, `minmove`, `pricescale`, `employees`, `shareholders`, `shares_outstanding_*`, `recommendations_*` and `target_price_*` its numbers. What the run doesn't supply is `na`, and the warning `PF-W1520` names each read of such a fact.

### `varip`

A historical bar is calculated once, so a `varip` keeps its value like a `var`. With `calc_on_order_fills` or `calc_on_every_history_tick`, and on a live bar with `calc_on_every_tick`, a bar can be calculated more than once: a `var` goes back before each calculation, a `varip` keeps its value.

### Libraries and drawings

A strategy can import a library when its source is handed to `transpile(..., libraries=...)`. An import of a built-in namespace that names only built-in functions does nothing.

The geometry of lines, boxes, labels and fills is real state (`drawing.hpp`): what a strategy stores there it reads back.

---

## Reproducibility

How the Pine v6 identifier list was checked:
1. Open the Pine v6 reference at `https://www.tradingview.com/pine-script-reference/v6/`
2. The identifier list is the 941 entries the reference carries (Types → Variables →
   Constants → Functions → Keywords → Operators → Annotations)
3. In the order the reference presents them, that is the flat list used above
4. Re-check it against the reference when the reference changes

To re-derive the PineForge runtime surface:
1. Read all `*.hpp` under `include/pineforge/` and catalog every class, free function, and inline helper
2. Read `src/engine_internal.hpp` for additional internal types
3. Cross-reference against `docs/coverage.md` for the authoritative module-level summary
