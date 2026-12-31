# From 1.16.0 to 2.0.0 {#upgrading_2_0}

@tableofcontents

Take 2.0.2: it is 2.0.0 with live runs mended.
Regenerate C++ from Pine scripts with codegen 2.0.2.
Rebuild all strategy libraries and hosts with the 2.0.2 headers and engine.
See the [full changelog](../../CHANGELOG.md).

## What you meet first

1. **Margin calls:** The engine checks at the open, at each turn in the bar's path, after each fill and at the close.
   Check prices and total units: a call can fill at the close or repeat if fees or slippage leave a shortfall.
2. **Call names:** Expect `Margin call 0`, `Margin call 1` and so on, with comment `Margin call`, unless your program supplies its own names or comments.
3. **Fractional sizes:** Without a quantity step, a script's openings keep their first six digits, never finer than `0.00000001`, and whole units are never cut. A program's own sizes are cut to eight decimals.
   Set `qty_step` in the symbol data and close the booked sizes to leave no fraction behind.
4. **Waiting orders:** By default, more than 100,000 unfilled orders stop the run, including standing exits without units.
   Reuse the exit ID for the same entry or set `max_unfilled_orders`.
5. **Trading days:** Hours such as `0900-1700` now mean Monday to Friday.
   For weekends, name the days as in `0900-1700:1234567`, or use `24x7` for continuous trading.
6. **Trailing stops in programs:** A trail can only close a position.
   To open one, use a stop or send a market order when your own trail triggers.
7. **Signed prices:** An order for a number of units, given in the call or as the script's default, can trade at zero or below.
   Keep the sign for margin and fees: 1% on two units at -100 credits 2.
   At a price of exactly zero there is still no margin call. A script's report now shows a profit of 0 for a trade that closes there, where 1.16.0 showed what the trade had made.
8. **Hours that end a minute behind the last bar:** If your market's hours end so, such as `0845-1346` or `1500-0500,0845-1346`,
   write that minute as extended hours before you upgrade a live run: `0845-1345E0845-1346`. 1.16.0 joined the last minute to the
   bar before it. 2.0.0 counts it as a bar of its own and waits for it: a live run whose feed has no such bar does not start when
   its warmup holds a whole day, or stops when the next session begins, also with a position open. A backtest goes on; if its data
   have trades in that minute, charts and requests get one short bar more each day. If they have none, a requested day on
   `0845-1346` comes with the next session's first bar for the types `forex`, `cfd` and `crypto`, which is also the type of a run
   that names none, as in 1.16.0. For the type `futures`, or with the minute as extended hours, it comes with the day's last bar.
9. **Live ledgers:** No ledger of 1.16.0 goes on in 2.0.0; the start ends with `native ledger deployment identity or schema mismatch`.
   If 1.16.0 is still running, let it deliver what its ledger has not sent, and stop it; if it has stopped already, leave the rest unsent. Compare the strategy's open position with your broker's, then [begin the run anew](https://github.com/pineforge-4pass/pineforge-engine/blob/main/runner/README.md#begin-a-run-anew):
   with an address for your orders a new ledger alone sends every order since the end of your history once more.
   A ledger of 2.0.0 or 2.0.2 ends its start with the same words once you build the strategy library again, or name another fact
   of the market, such as `extended_hours`. Begin the run anew then, too.
10. **Leaving in parts:** With `close_entries_rule = "ANY"`, a `strategy.close` for a part trades once on each trade, as an exit does.
    A script that calls it for a half on every bar closes the first half only, where 1.16.0 went on with a half of the rest.
    An exit without `from_entry` no longer closes the rest of a trade where that is no larger than its own part.
    Give each part an ID, or a close call, of its own.

## For scripts

### Calls that can stop a run

- The converter 2.0.0 checks types, names and arguments as TradingView does, so it refuses some scripts that 1.16.0
  converted. Its message names the line and the cure, and the [converter's change log](https://github.com/pineforge-4pass/pineforge-codegen-oss/blob/main/CHANGELOG.md)
  lists what it refuses and what it reads otherwise.
- Give `strategy.entry`, `strategy.order` and `strategy.exit` nonempty IDs.
  Cancel a pending entry or order before switching sides under the same ID, or use a new ID.
- Use positive sizes for `strategy.entry` and `strategy.order`, and for `strategy.close` under `close_entries_rule = "ANY"`, even to cover a short.
  A FIFO close or `strategy.exit` takes the absolute size.
- At a price below zero a default size that comes from money, an amount of cash or a share of equity, can stop the run, and so can a commission per order that is larger than the share of equity.
  Give such an order a `qty`.
- With both margins at 0, an order whose default size is a share of equity stops the run while the equity is below zero, and so does `strategy.default_entry_qty`.
  Give the order a `qty`, and don't ask for the default size then.
- Without `qty`, `strategy.close` and `strategy.exit` require `qty_percent` above 0 and at most 100.
  Leave it out to close the full amount.
- An explicit size above a trillion units stops the run.
  Cap a size that the script works out, for example with `math.min(size, 1e10)`.
- Give `strategy.risk.max_drawdown`, `max_intraday_filled_orders`, `max_intraday_loss` and `max_position_size` positive limits or omit the calls.
  Zero or negative limits stop the run, as does `max_position_size(na)`.
  `max_intraday_filled_orders(na)` means one fill a day, and `max_cons_loss_days` needs at least one day.
- By default, a pair past 50,000 in a map, an element past 100,000 in an array or a cell past 100,000 in a matrix stops the run.
  `--limit-map-pairs`, `--limit-array-elements` and `--limit-matrix-elements` move these ends, and 0 takes one away.
- A text longer than 40,960 characters stops the run, too, and no setting moves that end.
  Cut it with `str.substring()`, or keep the pieces in an array.
- In `request.security()` and `request.security_lower_tf()`, a number of minutes above 1,440 or of seconds above 86,400 stops the run.
  Use `D`, `W` or `M` with a multiplier, for example `"2D"` instead of `"2880"`.
- A text that is no timeframe, such as `"4H"`, stops the run; 1.16.0 read it as 4 minutes.
  Write minutes, as in `"240"`.
- Inside a request, `request.security_lower_tf()` stops the run when its timeframe is larger than that request's, and the unit decides before the number: `"D"` is larger than `"1440"`.
  Give the outer request the larger timeframe, and write a day the same way in both, as `"1D"` or as `"1440"`.
- In the record of another symbol, give the hours in `session` and their kind in `session_kind`. `"regular"` or `"extended"` in `session` stops the run,
  and so does a session flag in a request of minutes or hours when the record names no hours.
- In `str.format_time()`, use `MMM` for a short month name and quote literal letters, as in `"yyyy-MM-dd'T'HH:mm"`.
  Unknown pattern letters stop the run, and `%` prints as written.
- In `str.format()`, a pattern that can't be read stops the run, such as `"a{"` or `"{x}"`, and so does a text under `{0,number}` or `{0,date}`.
  Put a brace that should be printed between single quotes, as in ``"'{' {0} '}'"``.
- A number pattern that TradingView refuses, such as `"0#"`, `"#.#0"` or `"#,"`, stops the run in `str.tostring()`, `str.format()` and `log.*()`; 1.16.0 printed a number with it.
  Next to the point stands `0`, and `#` only outside of it: write `"#0"` and `"0.0#"`. Put a text in quotes and write an apostrophe twice: ``"0.00'EUR'"``, ``"0 o''clock"``.
- A constant or input length of 0 or less now stops the run in `ta.stdev`, `ta.linreg`, `ta.alma`, `math.sum` and others as well, as it did in `ta.sma`.
  So does a percentage outside 0 to 100 in the two percentiles. Give the input a range, as in `input.int(14, minval = 1)`.
- Matrix calls stop the run when their arguments don't fit: a row or a column outside the matrix, sizes that don't match in `matrix.sum`,
  `matrix.diff` or `matrix.mult`, a `matrix.reshape` to another number of cells, a new row of another length than the matrix has columns.
  Check `matrix.rows()` and `matrix.columns()` first.
- `matrix.inv` stops the run when the size of the determinant is below about 0.00000000001; `matrix.pinv` still gives a result there, but it stops for a matrix of more than 316 rows that isn't square.
  `matrix.rank` needs at least as many columns as rows, `matrix.eigenvalues` and `matrix.eigenvectors` a finite number in every cell.

### Orders the engine can refuse

- If the size is within the script limit but cannot be counted in steps, the engine refuses the order and continues the run.
- With a margin of 0 on one side only, equity above zero and a minimum move that is an even number, every order that opens
  on the side at 0 is refused. An order that would turn the position onto it is refused, too, and the old position stays.
  Give that side a margin above 0 as well, or set both sides to 0.
- With a negative margin rate for a side, openings on it can be refused while the equity is below zero; 1.16.0 skipped the money check.
  A rate of `na` uses the symbol's rate or 100%.
- With negative equity an unaffordable `strategy.order` leaves the old order in place.
- An entry or a plain order that the account can't pay is refused whole, at its call and once more when it trades at market, at an opening or as a stop; 1.16.0 could open it behind a gap and lose a part to a margin call.
  Leave room for a gap when a size takes nearly all of the equity.
- An order that adds to a position is refused when the margin left doesn't cover it, and so is an entry or a plain order that makes
  a position smaller when what is left can't be funded. Use a close when a reduction must go through.
- A fill refused for lack of funds ends the order's cancel group without trading any units.

### Names in webhooks and closed trades

Update webhook `order.id` checks and `match.order_id` in `--webhook-routes`.
`<k>` counts `strategy.close` call sites from zero.
`<n>` numbers margin calls from zero.

| Close | Webhook in 1.16.0 | Webhook in 2.0.0 |
|---|---|---|
| `strategy.close("L")`, including a partial close | `__close__L` | `Close entry(s) order strategy.close_<k>` |
| `strategy.close("")` | `__pine_close_all` | `Close entry(s) order strategy.close_<k>` |
| `strategy.close_all()` | `__pine_close_all` | `Close position order` |
| Margin call | `__margin_call__` | `Margin call <n>` |
| `strategy.risk.max_drawdown` | Empty | `Close Position (Max Drawdown)` |
| `strategy.risk.max_intraday_loss` | Empty | `Close Position (Max intraday Loss)` |
| `strategy.risk.max_intraday_filled_orders` | Empty | `Close Position (Max number of filled orders in one day)` |
| `strategy.risk.max_cons_loss_days` | No alert; position stayed open | `Close Position (Max consecutive loss days)` |

The webhook names the order, while a trade's exit ID says what it closed.
For Pine trades, `strategy_closed_trade_exit_id` now agrees with the trade list and `strategy.closedtrades.exit_id()`.
Pine already used the entry name for a named close.

| Close | C exit ID in 1.16.0 | C exit ID in 2.0.0 |
|---|---|---|
| `strategy.close("L")` | `__close__L` | `Close entry(s) order L` |
| `strategy.close_all()` or empty target | `__pine_close_all` | `Close position order` |
| Margin call | `__margin_call__` | `Close position order`, with comment `Margin call` |

Risk closes use the reason in the webhook table as their exit ID.
Orders from `strategy.entry`, `strategy.order` and `strategy.exit` keep their own IDs.

Where the script gives no comment, the webhook's `order.comment`, `strategy_closed_trade_entry_comment`, `strategy_closed_trade_exit_comment` and `strategy.closedtrades.entry_comment()` hold the text of the trade list: the order's ID or, for a close, its name there.
They were empty in 1.16.0, so change a receiver that looks for an empty text.

### Settings to remove

The following settings stop a run before its first bar.

| Old setting | What to use instead |
|---|---|
| `day_starts_before_first_trade` | For a day starting at 17:00, use `1700-1700` instead of `1800-1700`. |
| `session_legs` | Join windows with `U` for one risk day or separate them with a comma. |
| `chart_ema_na_warmup`, `security_chart_only_range` | Start the data earlier. Averages wait for a full window. |
| `security_range_start_na_warmup` | Give the start in `security_range_start_ms`. |
| `historical_security_lookahead_projection` | Set `lookahead` on the request. |
| `intraday_cap_skip_noop_market_fills`, `intraday_cap_count_pooc_full_close_fills`, `intraday_cap_defer_pooc_close` | Omit them. Only fills count, and order timing sets the close. |
| `flat_retained_child_fresh_parent_order`, `margin_zero_cover_full_liquidation` | Omit them. The order and margin rules set priority and call size. |

### Running a script

| What you used in 1.16.0 | What to do in 2.0.0 |
|---|---|
| Matching `run_json.py: error:` in container output | Match `run_request_invalid`. The container runs `pineforge-run`. |
| A shortened option, such as `--warm` | Its full name, `--warmup`. |
| `--metrics-only legacy` | `--metrics-only`; the numbers are the same. |
| `--report-mode` | Drop it. Reports are full. |
| `--tv-compat` | Set `--max-symbol-feeds 256 --max-inventory-bytes 8388608 --limit-ta-lookback 15000`. |
| `PINEFORGE_TV_COMPAT` | Unset it even if it is `0`. Set `PINEFORGE_MAX_SYMBOL_FEEDS=256`, `PINEFORGE_MAX_INVENTORY_BYTES=8388608` and `PINEFORGE_LIMIT_TA_LOOKBACK=15000`. |
| `PINEFORGE_COMMAND_SCRATCH_MAX_BYTES` | It limits nothing any more, and the run doesn't say so. To limit what a run writes to a disk, set `PINEFORGE_WORK_FILE_LIMIT_BYTES`, but not to the old number: the old limit counted one store alone, the new one counts [every file of the run](@ref memory_work_files). A run that needs more ends with `run_resource_quota_exceeded`. The message names an option of `pineforge-run`; in the container raise the variable. Don't set it for a live run: the files grow for as long as the run lives, and at the number it ends, whatever position it holds. |
| Starting `pineforge-live` again, which played every recorded input | In a ledger of 2.0.0: the same command. It now loads the state that it keeps beside the ledger, `<ledger>.state`, and plays only the inputs after it. A program in C++ still plays all of them. |
| Minutes outside trading hours in one-minute live data | Omit them from warmup and live input. Stop 1.16.0, then [begin the run anew](https://github.com/pineforge-4pass/pineforge-engine/blob/main/runner/README.md#begin-a-run-anew). |
| `type`, `ticker`, `currency`, `basecurrency`, `description` or `volumetype` in the file of `PINEFORGE_SYMINFO` | Check what you wrote there. The container left these fields out and now hands them to the script, so `syminfo.type` can read `"stock"` where it read `"crypto"`. |
| Live bars or trades stamped at the close itself, which the day's last chart bar holds | `--syminfo closing_prints=last`, in a program `strategy_set_syminfo_metadata(s, "closing_prints", 1)`. Without it, on a chart longer than its input, the run refuses such a bar and can leave out such a trade, because that chart bar is now calculated at the close and no longer with the next day's first input. If the feed sends such prints in front of a break inside the day as well, such as noon in Hong Kong, the value is `all`, in a program 2. If you aren't sure, leave all such bars and trades out and don't set it. Take a version behind 2.0.2 for this: with 2.0.2 they have to stay out on some charts, and those in front of a break on every one. With engine 2.0.0, which is in the images 2.0.0 and 2.0.1, a script that requests larger timeframes can trade differently with such bars than in a backtest ([Backtest vs live](@ref backtest_vs_live)). |
| `barstate.ishistory` or `barstate.isrealtime` in a live run | Check what the script does there. New bars now count as realtime; 1.16.0 took them for history, so an order behind `barstate.isrealtime` can go out for the first time. |

## What gives another answer in a script, and why

### Money and margin

- The exchange rate at the chart bar's open applies throughout the bar, and the opening margin check comes before the rate changes.
- Currency conversions return `na` before the first supplied rate.
  With daily closes, Pine sizes orders at a rate of 1 until the currency pair's first full day has ended and its next one has opened.
- With `currency = currency.USD` in the script, a rate that you hand in now counts, unless the run names the symbol's currency as USD.
  1.16.0 left it out without a word, so sizes and amounts can change.
- Equity budgets round to ten significant digits before deducting the order fee and rounding down to whole steps.
  Cash and equity orders keep the size calculated at the call, including slippage for stops.
- The engine divides the unrounded shortfall by the declared margin and rounds that result to ten significant digits, which can shift the call by a step.
- `strategy.margin_liquidation_price` rounds the break-even margin level down for longs and up for shorts; at exact equality the call comes one tick later.
- Another shortfall at a fill replaces a waiting call with a new number and queue position; a call already due can reverse a position another order just closed.
- With `"ANY"` at the close, a pending call gets its share of each lot first, unless `strategy.cancel_all()` clears it and the new call gets what the close leaves.
- A daily loss, drawdown, fill or losing days limit blocks new and waiting Pine margin calls while it holds, but a call already trading finishes.

### Risk limits

- `strategy.risk.max_cons_loss_days` compares closing equity with the previous day's, including open profit and fees, even on days without a close.
- Risk limits can only tighten during a run, and the first cash or percentage limit reached wins.
  Computing `base * (percent / 100)` can shift a trigger at exact equality.
- Pine checks daily loss on price changes and fills, but drawdown only at fills that close units.
  A breach can close the position at the next turn, or at the next open after the close.
- One risk close keeps its size and names any new lot after the last limit reached. The limit on losing days sends a close of its own: both trade at the same opening, and the second one opens a position on the other side.
  Ties at one fill count in order: daily loss, drawdown, daily fills.
- Where the order that reaches `max_intraday_filled_orders` fills at a bar's opening, the position closes at the opening price, too. With `slippage`, 1.16.0 closed a long position there at the bar's high and a short one at its low.
- Waiting Pine orders survive a risk close and can reopen the position; exit trails can still start and move.
  1.16.0 took the waiting orders of a C++ program away when a limit was reached.
- A C++ program's `strategy_close()` that is called while a limit holds sends no order, and the run doesn't say so.
  Under `close_entries_rule = "FIFO"` it is gone: call it again once the limit no longer holds, and it trades at the next open.
  Under `"ANY"` it is kept and can still trade on a later day.
- `max_position_size` checks each entry at the call, so two waiting IDs for six units can open twelve under a limit of ten.
- Reusing the same ID counts its original waiting size.
  Above the cap an allowed entry on that side can open a negative lot and credit the fees.
- `strategy.exit` takes a negative lot whole with its sign, so a negative fill increases the other same-side orders in a reduce group.
- A percentage daily loss limit trips on nonpositive starting equity or `NaN`; a cash limit needs a positive start.
  Equity overflow blocks margin calls above the range and forces a full close below it.

### Orders and order groups

- When several orders of a script are due at one price, the buys trade before the sells, on each side market orders before stops, and the limits come last.
  1.16.0 mostly went by the order of the calls, so a limit that waited could trade ahead of a market order at the next open.
- When one rise or fall of a bar reaches several waiting entries, the trade that the price reaches first is the older one, and a later close takes it first; 1.16.0 put a stop entry from an earlier bar first.
- A stop entry trades on the bar that reaches it also when that bar has opened and closed another trade. In a script that calculates once a bar, 1.16.0 let it wait for its price from the next bar on.
- Without a step, entries and plain orders keep six significant digits but preserve whole units.
  Sizes round down at step boundaries, and anything below `0.00000001` drops out.
- `strategy.position_size` and the sizes of trades can differ from 1.16.0 in the last digits: 1.0089 units read `1.0089000000000001`.
  Compare sizes with a small tolerance, not with `==`.
- In `strategy.exit` and `strategy.close`, a `qty` below one quantity step counts as not given, so the call can close all that it covers.
  1.16.0's exit closed the fraction. Leave the call out when the size is that small.
- `strategy.close("", qty = 1)` closes one unit, and a `qty_percent` there its share; 1.16.0 closed the whole position.
- An exit's `qty` and `qty_percent` count for every trade that it covers, with `from_entry` and without: with three trades open, `qty = 1` closes 3 units, where 1.16.0 closed 1.
  To close a part of one trade alone, give each entry an ID of its own and name it in `from_entry`.
- An exit without `from_entry` also trades when it is sent together with two or more new entries; 1.16.0 lost the call.
- With `close_entries_rule = "ANY"`, `strategy.close` and `strategy.close_all()` also close the trade that an entry opens at the same price; 1.16.0 left it open.
- When an exit closes the whole position and an entry opens a new trade at the same price, that trade has no exit until the script calls it again; 1.16.0 closed it with the old call.
  Call the exit on every bar.
- What a `strategy.order` opens just before a close of the same calculation stays open; 1.16.0 closed it as well.
- The same close called twice in one calculation, behind an entry on the held side, closes only as many units as that entry adds.
  Call it once to close what is held.
- With `close_entries_rule = "ANY"`, closing a part of one entry by name and then reducing the position with `strategy.order` in the same calculation can leave another entry's exit at rest, as a chart platform does.
  Call the exits on every bar; it then works again one bar later.
- A `qty_percent` is cut down to whole steps as well, so exits of 33.3, 33.3 and 33.4 percent can leave a few steps open.
  Leave the percentage out of the last one; it then takes all that is left.
- Pine checks direction and `pyramiding` at the call, counting earlier market orders.
- An oversized close opens the excess under its own ID.
  An opposite `strategy.entry` followed by `strategy.close_all()` in one calculation reverses the position.
- A script that calls more than one close in one calculation can keep a position, as on TradingView.
  With 3 units of "A" and 4 of "B" held, `strategy.close("A")` closes the 3, and a `strategy.close_all()` behind it closes nothing more, or with `close_entries_rule = "ANY"` 1 of "B".
  With `"ANY"` such a close stays at work until no trade is left: it closes at once what an entry opens in the meantime.
  A later `strategy.cancel()`, or a `strategy.exit()` that reaches the open entry, can let it close the rest.
  A second close for the same lots can also take back the first. 1.16.0 closed all. Use one of them.
- Market orders belong to no group in a script.
- Cancelling a resting order ends its cancel group.
  Changing the order kind, trigger or group does the same, but a new price or size under the same ID does not, as long as the kind of price and the group stay the same.
- In a reduce group a fill lowers the orders on its side and cancels those on the other side.
- When one opening reaches an entry and a plain order of one cancel group, only the first one trades; 1.16.0 let both trade.
  In a reduce group, stops of one side that one opening reaches together each trade their whole size.
- Exits sharing `oca_name` reduce one another by the fill size, except for inactive trails and exits still waiting for an entry.
  When they reach several lots at one price, which lot gives up units next isn't fixed on TradingView, so a trade list can name another lot there. The price and the units of the group are the same at that moment; what a later exit finds on the lots can differ.
- A `strategy.exit` whose prices are all `na` never trades but holds its units against later exits. In 1.16.0 such an exit also closed the trade that it was sent with, at the same opening and the same price.
  If an exit should hold nothing before it has a price, call it only then.
- Changing price or size under one ID loses priority.
  Changing an exit's alert or comment also puts it last and restores its requested size after a group reduction.
- A second call of a waiting entry or plain order that comes to no units takes that order away. Leave the call out to keep it.
- An exit with no open or pending entry disappears, and closing the last named lot can end a general exit with the same ID.
- Each lot measures `profit`, `loss` and `trail_points` from its own price and tracks its own best price.
- The engine rounds the trail start after adding the full distance, so zero ticks means an immediate start.
  At that price it can fill orders and check margin.
- Changing `trail_offset` keeps the start and best price.
  A part of a tick is dropped. A missing offset counts as zero, so the first touch can fill. A negative one puts the stop beyond the best price, so the next opening can fill it at once.
- When stops round to the same tick, the nearer one supplies the comment and a tie favors the fixed stop.
  An empty comment falls back to the exit comment, then its ID.
- A zero or negative `profit` or `loss` now sets a level, and a stop crossed at zero fills at the next waiting price or the end of the move.
- Pine keeps prices between ticks but tests and fills orders on ticks; below zero a rising price uses the lower tick and a falling price the upper.
- With price bands, Pine now uses the declared tick for orders, `syminfo.mintick` and `math.round_to_mintick()`.
- `backtest_fill_limits_assumption` applies to every Pine limit, filling at the limit for an exact touch of the required distance and possibly better beyond it.
- Huge finite entry levels stop at the last tick; exits beyond it never fill.
  Entries omit infinite levels, while exits treat positive infinity as reached and negative infinity as absent. Where the symbol's minimum move is several price steps, it can be the other way round, as with 0.25 and prices to 0.01.
- Pine accepts orders from the exact trade start, and `immediately = true` closes after the calling calculation, which still sees the old position.
- With fill calculations enabled, one calculation follows all fills at a price or runs at the next turn; before a gap, new orders wait for the open.
  A limit sent there at a level that the price has already gone beyond fills at that price; 1.16.0 booked it at its own level.
- Live orders normally trade on the next update, or at the next open after the bar's last calculation.
- On live input a limit fills at the market's price where a bar opens beyond it, and where the first update after its call is at its price or beyond; 1.16.0 gave it its own price.
  The exits of a new trade are looked at when the move that opened it ends, so a stop that this move has passed closes the trade at once.

### Hours and the calendar

- `1800-1700` starts at 18:00, so four-hour bars start at 18:00 and 22:00. Give `1700-1700` where the days begin at 17:00.
- A daily bar stamped at the session's close, such as a share's at 16:00, counts for the day that ends there. 1.16.0 counted it so in a requested week or month, but for the next day in several days, such as `"2D"` or `"3D"`. Nothing in such a file tells the two apart, so the run warns (`days_stamped_at_a_close`).
  If your file stamps each day at the close before it, Monday's at Friday's, stamp them at their openings, or hand in the chart's shorter bars as an auxiliary feed, too, whose prices show which it is; else a week or a month begins a day late and ends with the first day of the next one.
- A comma starts a new session, grid and risk day; `U` joins windows and `A` sets the start.
  For a Hong Kong share write `0930-1200A0900U1300-1600` instead of `0930-1200,1300-1600`. 1.16.0 counted that one text from 09:00; 2.0.0 counts bars from the opening unless `A0900` says otherwise, and `U` keeps the break inside one session.
  Empty windows no longer shift the first and last flags.
- On an extended chart the day of a daily limit starts with the first early bar. In 1.16.0 it started at the regular opening, so a strategy with such a limit can trade differently on this chart.
- `extended_hours` sets the bounds for the early and late session flags of an extended chart.
  Give such a chart its `regular_hours`, too. `session.ismarket`, `session.ispremarket`, `session.ispostmarket`, `session.isfirstbar_regular` and `session.islastbar_regular` go by them; without them every bar is in the market.
- `syminfo.session` gives `regular` or `extended`; set `regular_hours` and `extended_hours` for `time()` and `time_close()` to filter those hours.
- `timeframe.change(tf)` follows a new `time(tf)` opening, so supplying only regular hours can move the daily change past early bars.
- A schedule with different weekday hours now selects the right window even with a trailing space, and a session string without hours acts like no filter.
- The calendar or daily feed sets the day for `session.isfirstbar`, `timeframe.change("D")` and `ta.vwap`.
  The evening before a listed holiday begins the trading day behind it, once, if it trades. Trading on the holiday itself belongs to that day, too.
- When the clocks change, intraday bars count elapsed time from the local open, or local midnight for continuous sessions.
- On a chart with early and late hours a bar before the open or behind the close has a real `time_close`, its own end. So has a bar that opens in a midday break. In 1.16.0 both were `na`.
  On a continuous schedule the day's final bar stops at the next open even if its period would run longer.
- `time_tradingday` names the day for which a bar trades, by the exchange's clock.
  1.16.0 gave the day before on daily bars stamped at midnight UTC, the first day instead of the last one in a request of several days, a week or a month, and the date in UTC on hours without a close.
- `weekofyear` uses ISO weeks with the first Thursday in week 1.
  Pine groups weeks from the year's first Monday and months from January.
- Pine groups days from the year's first trading date.
  With explicit hours, multi-day `time()` counts the named days from January 1, including holidays.
- A Saturday or Sunday with bars inside the hours is a trading day of its own, also where the hours leave it out, and its week and month hold it.
  Where a night stands apart from the day, as in `1500-0500,0845-1345`, its bars go on into Monday's day, whether or not the hours name their days (@ref mtf).
- Daily bars stamped at midnight, at the exchange or in UTC, count for their own date where the run joins them into a chart of several days, weeks or months, and in several days, a week or a month requested on a daily chart.
  With the hours told, 1.16.0 counted each of them for the day before, except in a request of several days with a fixed timeframe: a week held Tuesday to Monday, and one that the script chose while it ran lost its Monday.
  The values change, and on such a chart the prices at which orders fill.
  Where the day before still trades at 00:00 UTC, as on a market round the clock in New York, a request for several days needs bars stamped with the exchange's own opening (@ref mtf).
- With the exchange's own daily bars beside a chart within the day, `time("D")` and `time("W")` give the opening of the session with which the day or the week begins; 1.16.0 gave the stamp of the daily bar.
- Weekly and monthly periods open on the first trading day; on intraday charts `time_close()` gives the next period's open, otherwise the last session's close.
- `1440` is a minute period, so `timeframe.isdaily` is false and separate windows can produce separate bars.
  A `"1D"` request combines them.
- Time zero now counts as a real time.
  Future `time()` calls can project beyond 100,000 bars.
- An interval without ticks makes no bar or fill; a supplied zero-volume bar still counts.
  At `stream_end` a trade at the close counts and a completed daily bar gets its calculation.
- A window that starts inside a chart bar begins with the next whole bar. The cut bar is the last warm-up bar; without a warm-up it isn't run. The date planner counts a session end inside a bar as the run does.
- In a run over a chosen range, orders that the script gives on the bars before the range are dropped at its first open; 1.16.0
  placed the ones of the last bar before it there. To keep those, start the range one chart bar earlier.
- On a chart of days or longer, an unfinished last bar is no longer calculated, so a run whose finer bars stop inside it ends with the bar before.
  Hand in all rows of that bar.

### Requests

- Higher periods finish on their last input bar, even when the timeframe is chosen at run time and only one bar makes the period.
- `session_holidays` and `session_corrections` set each day's end, so list early closes too or a value may wait until the next trading day.
- Beside another symbol, a day that closed early and that nobody told shows that symbol up to the usual close, with daily bars as in 1.16.0. The run now warns of it once (`other_symbol_beside_daily_bars`, `other_symbol_beside_unlisted_day`).
  Name the days off and the short days, all of them (@ref untold_close).
- With `lookahead`, another symbol's day, week or month shows from the opening of its market on, if the run has that symbol's hours. 1.16.0 showed it from its stamp on, so with days stamped at midnight UTC a chart round the clock read a day's last price hours ahead of its first trade.
  Give the hours in `session` of that symbol's record.
- A file of minutes or hours that gives each bar the time of its end shows another symbol one bar early, as in 1.16.0. Where the hours have a close, or an auxiliary feed stands beside the file, the run now warns of it once (`bars_stamped_at_their_end`).
  Give each bar the time of its opening (@ref stamped_ends).
- A file of the exchange's days, weeks or months that the midnight of another place cuts, such as 16:00 UTC for Taiwan, could show prices before they were there. Where the prices of the run's own bars show the cut, each bar now lasts from its stamp to the next one. Of a file that it can't read so the run warns once (`days_cut_elsewhere`).
  Leave such a file out, or cut it where the market's hours open (@ref days_cut_elsewhere).
- The exchange's own daily bars can be whole trading days that are stamped at another place's midnight, such as 23:00 beside `1700-1600`. Where their opening prices show it, a requested day, week or month begins and ends with the session; 1.16.0 had it begin at the stamp.
- Weeks and months start at their first scheduled session even without a chart bar there, and holidays before that session no longer make a period incomplete.
- A requested week, month or run of several days, such as `"2D"`, that began on a date before your data reads `na` until the first whole one has closed; 1.16.0 often gave the part it had.
  So does TradingView over a chosen date range where its own data begin inside such a bar, also where the market itself began there. Where the data reach back to its opening and only the first trade comes later, TradingView shows the bar; a run can't tell the two apart and gives `na` in both.
  Start the data earlier. A day or 240 minutes in which your data begin give the part they have, as in 1.16.0.
- A multi-day request counts scheduled days without bars when holidays are supplied and ends at the last trading close, including live and evening sessions.
  Without `lookahead`, the last bar of your data no longer shows a bar that still has a day to come.
- Requested days, weeks and months skip bars outside regular hours by default on intraday charts, and so does a chart of days, weeks or months that the run joins from shorter bars; set `session_kind` to `extended` to include them. With `regular_hours` as well, such a chart's requested days, weeks and months hold the regular hours alone and open with them.
  One bar that opens exactly at the close, with no other behind it before the next session, is the closing print and still counts.
- A request of several months, such as `"3M"`, takes those months together in every form.
  1.16.0 gave each month as a bar of its own in most forms: with `lookahead` on, beside the symbol's own daily bars, beside the finer bars of a daily chart, and wherever the script works the timeframe out while it runs.
- In a `U` session a bar ending in the break completes with the first bar after it; if two bars share an extended close, a backtest without lookahead shows the later one.
- Times, timeframe changes and session flags now follow the requested bars and symbol.
  With lookahead, `time` is the requested opening even if chart data starts later.
- A `"90"` request on an hourly chart uses real 90-minute periods when finer bars divide them, and conditional requests wait for the period to end.
- `request.security_lower_tf()` assigns bars where they end, even for uneven periods, also those that the day's close cuts short or that lack an input bar.
  Equal periods give one bar per chart bar; no data gives an empty array.
  In a run that joins the chart from shorter rows, 1.16.0 could give a chart bar elements of the one before: half an hour of them on 60-minute bars that open at half past, and all of them on a chart of days.
- Where nobody handed in finer bars, `request.security()` on a shorter timeframe reads `na` and `request.security_lower_tf()` gives an empty array; 1.16.0 stopped the run or made bars up from the chart bar.
  Hand them in with `strategy_set_aux_security_feed`, or with `pineforge-run` through `--aux-security-feed` and `--aux-security-input-tf`.
- With lookahead, `request.security()` on a shorter timeframe reads the finer bar at the chart bar's opening, also where the run joins the chart from finer bars; 1.16.0 read the last one there.
  Without lookahead it reads the last one that is over by the chart bar's end.
- Higher requests can use chart candles in gaps in finer data; with gaps on, missing values no longer repeat the previous bar.
- The last supplied daily bar ends with its day, and a feed supplied at the chart's own period takes precedence for requests at that period.
- Lookahead shows a completed period's final value from its first historical bar.
  Live higher periods with lookahead update at each trade.
- A finer Heikin-Ashi request with lookahead uses the previous bar if no supplied bar has started by the chart open.
- Requested `ta.ema`, `ta.macd` and `ta.tsi` wait for a full length of values and start from the average.
- Unless overridden, a backtest follows `use_bar_magnifier`; live streams use no magnifier, including for their starting bars.
- The magnifier now uses 2 seconds on a 15-second chart, 30 minutes on a 1,440-minute chart and 4 hours on a 7-day chart.
- The magnifier groups uneven bars by their last trade, keeps a bar's high and low also close to its open or close, and walks every finer bar through its own open, high, low and close, whatever sample count is set.
- With `calc_on_every_history_tick`, requests give values at each calculation and both `barstate.isnew` and `barstate.isconfirmed` are true each time.

### Indicators

- In a branch that some bars skip, `ta.change`, `ta.wma`, `ta.linreg`, `ta.supertrend` and others now read the chart's bars; 1.16.0 counted only the bars that ran the call.
  Call them on every bar, above the `if`, and use the value inside it. `ta.sar` gives `na` for the whole run where such a branch skips the chart's second bar.

### Reports

- Equity uses each bar's last fill or, without fills, the close.
  It deducts paid entry fees but no estimated exit fee, so monthly returns, Sharpe and Sortino can change.
- CAGR and Calmar use the closing value even if the equity curve ends at a fill.
  The live report also values open positions at the close.
- Run-up and drawdown percentages track their own peaks, apart from money amounts.
  A rise uses its ending high; below zero a trade's step to a lower low counts as well, as a part of the low before it. Drawdown is zero for a nonpositive base.
- The largest drawdown and run-up of the equity count every look at the account inside a bar, no longer only the bar's end, so `strategy.max_drawdown`, Calmar and the recovery factor can change.
  A trade's own run-up and drawdown take in every price while it was open, the one at which it opened included.
- A trade's highest profit and deepest loss in percent use the rate at each price and include the entry fee.
  `strategy.opentrades.max_runup()` and `strategy.opentrades.max_drawdown()` count that fee, too; 1.16.0 left it out.
- An open trade reports only the entry commission, but `strategy.opentrades.profit()` and `profit_percent()` also deduct the estimated exit fee.
- A closed trade's percentage return uses the entry value plus the entry fee as its base. The entry value counts in the account's currency.
  Buying 2 at 105 with a fee of 2 and selling at 104.75 with a fee of 2 gives -2.1226%, compared with -2.1429% in 1.16.0.
- `strategy.grossloss`, `strategy.grossloss_percent` and `strategy.avg_losing_trade` show positive losses; the average loss percentage stays signed.
- Fees round per unit, split entry fees and trade extremes round to ten significant digits, and totals rebuilt from rounded shares can differ in the last digits.
- A negative cost reverses the sign of returns and swaps gains and losses for drawdown and run-up; the largest win and loss percentages follow the return sign.
- Buy and hold invests at the entry of trade number 1 in whole steps, at least one, and ends at the last close on its tick.
  Time in the market counts the position after orders at the close.
- `max_contracts_held_all` and the long and short peaks count every opening fill.
- Empty groups show zero average bars, losses without wins give a zero win/loss ratio, and best and worst trades are missing until a trade closes.
- Overflowing results appear as `null` in JSON, but `--metrics-only` still counts a win or loss by its sign.
- Pending `qty` shows working units or the requested size for a waiting exit, and different sizes at different prices get separate rows.
- Closed trades stay in fill order, reversals no longer swap entry numbers and the close cause follows the fill.
- Bar indices start at the first bar of the chart period.
  Modeled fills and Pine's live trade times use the bar open; the live trade list keeps the trade time.
- For a missing trade, Pine's open and closed `size()` and open `commission()` and `profit_percent()` return zero.
- `strategy.avg_trade`, `strategy.avg_winning_trade` and `strategy.avg_losing_trade` are `na` until such a trade has closed, and so are `entry_time()` and `exit_time()` of a missing trade; 1.16.0 gave 0.
  Test them with `na()` before you calculate.
- With a recorded range, entries start at midnight UTC on its first day, and CSV cumulative profit includes earlier exits and subtracts fees on open lots.
- `run_strategy.py` starts at the first price without a recorded range unless you set `ohlcv_start_ms`.
  It omits open positions for a slice of a longer run.

## For programs in C++ or C

Most of what stands above for scripts does not touch a program of your own: its orders, groups, limits and report keep the way of
1.16.0, but for what follows.
A program that is to trade like a script sets the values of both tables in [the native engine](native-engine.md) and sends its
levels on ticks. Then only its close is different: a close takes what is still there, never more, and waits for nothing. A script's exit still trades all its units when another fill at the same price has already taken its lot, whole or in part, as a margin call's sale can, and so can open the other side; and it rests while a margin call waits, until that call has sold from its lot or the script calls the exit anew.
An order at market that is sent while the lot is open takes its units off the script's exit at its call, not at its fill.
A script's exit looks after its own lot.
When the lot has fewer units than its exits name, the one called first has its units first and the next one gets the rest, and one that an earlier fill has cut goes behind the orders that wait.
A program does this with `replace` when it hears of the fill; a close that trades before then takes the units that it names.
A script's exit with a stop and a trail has one stop, the nearer of the two; two closes in a group do the same on a bar's way, but where an opening or a single trade jumps over both, the older one has its turn first.
With several lots under FIFO, a close that is sent with its entry has the scope `Book` and the units that the entry opens (`OwnerOpenedUnits`).
One that is sent later names the open lots with `BindOpenings` and its units, and it names them anew when those lots hold fewer units than it has.
Behind a limit for the risk, a close that names several lots gets its units back with the first look at any of them, a script's exit with a look at its own.

### Money and risk limits

- A margin call trades as soon as the check finds a shortfall, even at the bar's close or in a live run.
  It uses the price that exposed the shortfall plus slippage.
  If you use the default names, replace checks for `__kernel_liquidation__` and `Margin liquidation` with `Margin call <n>` and `Margin call`.
- A margin call also sells for its own fee and for what its price loses to slippage, so it can be larger than in 1.16.0.
  Set `margin_call_covers_cost` in `NativeMarginModel` to `false` to leave that out.
- An opening must pass the money check at the fill.
  If you fix its size at the call, for example as a share of equity, it must also pass at the call.
- The engine checks limits at the open, at the closing calculation and after each fill at the fill price.
  `FlattenAndBlock` closes the position immediately.
  The engine checks for a block at the fill and, for sizes fixed at the call, also at the call.
- As in 1.16.0, `max_consecutive_loss_days` counts a day as a loss if the day's closed trades lost money.
  Set `loss_days_count_open` to compare closing equity with the previous day's, including open profit and fees.
- An explicit 100% margin in `PineStrategyConfig` takes precedence over the symbol's rate.
- The day of the limits begins before the hook at its first bar's opening, so what a program trades at once in that hook counts for the new day; in 1.16.0 it counted for the old one.

### When orders trade

- At one price, orders trade one at a time in the order sent, regardless of kind, side or distance to the order price.
  Your program hears about each fill before the engine takes the next order.
- A priced order sent at the open or a turn can trade over the rest of the bar.
  A market order sent in a notice waits for the next open, as in 1.16.0, unless the run sets `order_rules.market_trades_on_the_way`.
  `execute_current` trades at once.
- A stop or a limit that a C++ program sends when it hears of a fill at an opening, or in the calculation behind that fill, trades there at that price if the price has already reached its level; 1.16.0 kept it until the price came to its level or to the bar's next turn.
  Don't put a protecting stop into a cancel group with an order that can trade before it, such as a stop for a part, a second entry or a reversing stop: that order can now trade first, and its fill ends the protecting stop.
- By default, nothing trades after the closing calculation.
  With `close_execution = NativeCloseExecution::AfterCalculation`, a run on bars lets only market orders trade there.
  Priced orders wait for the next open unless you set `order_rules.priced_orders_on_close`.
- A priced close without an owner looks for lots on its first turn.
  If you hold nothing then, it expires even if an entry fills later.
  A priced close takes all covered units at its turn, even a tiny first lot.
- A trailing stop on an opening with plain units compiles and the engine accepts it, but it never opens a position.
  The engine refuses a trailing opening at the call for a reversal, a sized order or an order the host names.
- In a run fed with single trades, a limit that an earlier trade has fallen short of pays its own price when a later one jumps over it; 1.16.0 gave it the later price.
- The order words are on [the order machine](../order-machine.md).
- Live orders normally trade on the next update, or at the next open after the bar's last calculation.
  `EveryModeledPoint` calculates at every point on the path (four on a plain bar) and after every fill.
  `EachPoint` is the one without the fills, `EachFill` the one without the points. Every choice has the bar's closing calculation, too.
  New is `EachStopWithFills`: one calculation for all fills of a stop, as in a script.
- A host built on `PineStrategyHost` can still send orders of its own beside its script's, and such an order may now open a position.
  At one price the order sent first trades first, whoever sent it. On the way through a bar 1.16.0 gave the script's order its turn
  half a tick early.
  The host hears of each fill before the script's next order trades, and what it trades there counts for the script's orders that still wait.
- Beside a program the same `strategy.close` called twice in one calculation under `close_entries_rule = "ANY"` closes its lot whole; in a script alone the second call takes most of it back. Version 1.16.0 closed the whole lot, with and without a program.
- When a script calls an entry at a price, an exit for it and then the same entry at market, and a program closes everything before they trade, the new position has no exit until the script calls it again. Call the exit behind the last call of its entry.
- To close, a program sends `Flatten` or `Reduce`, not a `Transact` of so many units: the script may have closed some already, and `Transact` then opens the other side.
- A market order that a program sends through the script's functions in the notice of a fill trades at that price, or at the bar's next price if the fill came between two of the bar's four prices.
  1.16.0 waited for the next opening.

### Order groups

- Market orders take part in their groups.
- Only a fill that completes an order ends the other orders in its cancel group.
  Cancelling, replacing or refusing an order affects only that order.
  A refused fill trades nothing and skips the fill callback.
- A fill reduces every other order in its reduce group by the filled quantity, regardless of side.
- An order that waits for its entry joins its group when that entry has filled. So an entry's own fill never lowers the exit of the lot that it opens; 1.16.0 lowered or ended it.
- A close of everything stays in its reduce group when another order has traded; 1.16.0 ended it.

### Times and reports

- Without a calendar, time zone or session, `ta::VWAP` resets at UTC midnight even before 1970.
- With the hours `1800-1700` a program's bars and its declared series count from 18:00, too. Write `1800-1700A1700` to count the bars of the day from 17:00, or `1700-1700` for a day from 17:00.
- With the hours `0930-1200,1300-1600` a program's bars count from 09:30; 1.16.0 counted this one text from 09:00. Write `0930-1200A0900U1300-1600` for those bars.
- `input_tf_seconds` reports the configured input period.
  `source_price_time_ms` gives the time of the price that triggered a modeled fill.
- `run_backtest` names no timeframe: it takes the distance between the bars, such as 45 minutes, and stops when that is no timeframe or could be several; 1.16.0 took the nearest of ten.
  It now answers `request.security()` as well, so a request of another symbol stops it until you hand in that symbol's bars with `strategy_set_symbol_feed`.
- `strategy_last_bar_dual_entry_path` returns zero; read the fills to see which entry won.
- If your C++ host called `strategy_close_all()` itself, match the exit ID `Close position order` instead of `__close__`.
- `strategy_pending_order_fill_qty` accounts for earlier market orders and closes, so an entry after a close shows the size it opens.
- A result too large for a double appears as `NaN` in C and C++ reports.
- A closed trade's percentage return uses the entry value plus the entry fee as its base.
  Buying 2 at 105 with a fee of 2 and selling at 104.75 with a fee of 2 gives -2.1226%, compared with -2.1429% in 1.16.0.

### Rebuilding hosts and reading C reports

| You wrote | Write now | Why |
|---|---|---|
| A C++ file that converter 1.16.0 wrote | Convert the Pine script anew | The old file still compiles, unless it calls `math.random`, but it keeps what that converter got wrong: its closes show other numbers than TradingView's, a `strategy.risk` limit with a fixed value does not hold from the first bar, and most of the strategy's figures read 0 in their history. |
| A comparison of the text of a refusal | A comparison of its code | The text can say more than in 1.16.0. The codes are the same, but for a few that the change log names. |
| A versioned namespace for the strategy host or run settings | Names without the version, such as `NativeStrategyHost` or `NativeRunSpec` | The inner names change with a version. Rebuild and relink all C++ objects. |
| An old module or live layout | `PF_ABI_VERSION` and `PF_STREAM_ENGINE_LAYOUT_VERSION` from the release headers | Rebuild the library before loading it. |
| A generated C++ file inside a namespace of your own | One library for each strategy | The file names its own types from the global namespace, so it compiles there only. |
| A class of your own built straight on `BacktestEngine`, with its own `on_bar` | Build it on `NativeStrategyHost` and override `on_native_bar` | `BacktestEngine` is another name of `NativeStrategyHost` now, and its `on_bar` is final. |
| Version 1 native C callbacks | `PF_NATIVE_API_VERSION` 2 and a full `pf_native_callbacks_v1` | An old table is refused when the host is created. Check yours with `pf_native_validate_callbacks_v1`. |
| `pf_native_request_v1` from an old header | Nothing, but compile again | The fields from `owner` on lie 8 bytes lower; the size stays 208 bytes. |
| An old `pf_trade_t` array or the 64-byte `pf_report_sink_summary_v1` | Append `entry_commission` to mirrors of a trade; version 1 and 72 bytes for the summary | The summary has `open_count` at its end. |
| All rows in `num_trades` and in the divisor of `avg_trade`, in the report of a script | Closed rows only | Wins, losses, `best_trade` and `worst_trade` leave open positions out, too, and so does the `summary` of the container's report. |
| Open fees left out of the totals of a script's report | Deduct them in `net_profit`, include them in `gross_loss`, `avg_loss` and `commission_paid` | A native run keeps the totals of 1.16.0. `NativeRunSpec::report_entry_fee_when_paid` gives it the script's way. |

### Margin settings and callbacks

The C names stand in brackets.

| You wrote | Write now | Why |
|---|---|---|
| `sizing = NativeLiquidationSizing::RestoreMinimum` (`PF_NATIVE_LIQUIDATION_SIZING_RESTORE_MINIMUM`) | `margin_call_multiple = 1.0` | C++ starts with it. C has no default, so set it there. |
| `sizing = NativeLiquidationSizing::ShortfallMultiple` with `shortfall_multiple` (`margin_shortfall_multiple`) | The same number in `margin_call_multiple` | The field has a new name and always counts. |
| `sizing = NativeLiquidationSizing::Flatten` (`PF_NATIVE_LIQUIDATION_SIZING_FLATTEN`) | A large multiple, such as `margin_call_multiple = 1.0e9` | A call never sells more than is held. |
| `check = NativeLiquidationCheck::PathAdverseExtreme` or `PathAdverseExtremeMark` | A stop of your own at `native_liquidation_price()`, if you want to be sold at that level | Every call trades at the price that shows the shortfall. |
| `check = NativeLiquidationCheck::CalculationOnly` | Leave the maintenance rate out, compare `native_marked_equity(mark)` with your own requirement and send a close | The account looks at every corner of a bar and behind every fill. |
| `basis`, `level_base` (`margin_equity_basis`, `margin_level_base`) | None | The marked equity counts, with the fees of open entries taken off. |
| `liquidation_min_units` (`margin_has_min_units`, `margin_min_units`) | None | The units of a call are cut to whole steps. Where none is left there is no call. |
| `margin_check_allowed`, `resolve_margin_requirement`, `resolve_margin_call_units` and their view types (`on_margin_check`, `on_margin_requirement`, `on_margin_call_units`) | None. Read `equity` and `required` in the notice of the call. | A host can't skip a check or change the units. The call goes through `resolve_execution_terms` and `validate_execution_precommit` like every order. |
| `NativeRunSpecField::MarginShortfallMultiple` (`PF_NATIVE_SPEC_FIELD_MARGIN_SHORTFALL_MULTIPLE`) | `NativeRunSpecField::MarginCallMultiple` (`PF_NATIVE_SPEC_FIELD_MARGIN_CALL_MULTIPLE`) | The field has a new name. |
| Settings that switch margin calls off | Leave the maintenance rate out and keep the opening rate | The money check at an opening stays. |
| `PineStrategyHost::set_margin_call_enabled`, `margin_call_enabled` | A margin of zero for the side | This also ends its money check at an entry. |

### Orders and fills

| You wrote | Write now | Why |
|---|---|---|
| `PF_NATIVE_CAPACITY_POINT_BUDGET`, `capacity_units`, `native_order::PointBudget` | Several smaller orders, each at a price of its own; at the market, the next one when you hear of the last one's fill | An order has no limit on its units per price any more. |
| An opening that waits for another order's fill | An ordinary order, sent when the notice of that fill arrives | Only a close can wait. An opening gets `InvalidOwner`. |
| An opening with `native_order::Trail` | `native_order::Stop` | See "When orders trade" above. C reports a refused one as `PF_NATIVE_REJECT_INVALID_TRIGGER`. |
| Sizes in steps of a `quantity_grid` that is no whole number of `0.00000001` | Sizes that are whole numbers of both | Any other size is refused with `OffGrid` (`PF_NATIVE_REJECT_OFF_GRID`). |
| `settle_native_execution_at`, `settle_native_reversal_at_v1` and their other forms | `submit`, a turn as `native_order::ReverseTo` with the target position; `execute_current` to trade at the present price | The functions that only ask what a trade would do (`inspect_native_...`, `project_native_...`) stay. |
| `settle_with_context`, `settle_with_membership`, `inspect_with_membership`, `project_with_membership`, `settle_source_staged_execution`, `settle_reversal_with_lifecycle_v1`, `preview_native_settlement_commit`, `execution::LifecycleIntent` and what belongs to it | Ask `inspect_current_execution` | It tells the readiness and the account behind a trade at the present price. |
| `order_action::plan`, `order_action::Plan` | `inspect_native_settlement` | It says what an order would close and open. |
| `compat::pine::kernel_trail_stop_level` | `trail_state(handle)`: `current_level`, once `activated` is set | The stop belongs to the live order. |
| `strategy_close` without `callsite_token`, twice for one entry, in a host built on `PineStrategyHost` | In one calculation, one close for all that is wanted. With `close_entries_rule = "ANY"`, a token of its own for each step on a later bar: 1, 2, 3, and another name for an entry that comes in while one is open | The second call takes the place of the first now, as long as that one waits. With `"ANY"` a token closes its part of an entry once, and takes the same part from a new entry of the same name as it opens. |
| `strategy_close` without `callsite_token`, in a Pine script that you carried over by hand | The number of the written `strategy.close` as `callsite_token`, counted from 1, the same for all closes of one written line | With `"FIFO"` only the last close of one line trades in a calculation, as on TradingView. Without a token each entry is closed. In 2.0.0 all calls without one were one close. |

### Lots, money and settings of a host

| You wrote | Write now | Why |
|---|---|---|
| `pyramid_entries_` where a `std::vector<PyramidEntry>` is wanted | `std::vector<PyramidEntry> lots(pyramid_entries_.begin(), pyramid_entries_.end());` | It still reads and writes like a vector, but it is none. Take the copy, or a reference to one lot, anew each time: a lot's largest gain and loss stand there as they were when you took it. |
| A lot into `pyramid_entries_`, or another size there, to move the position | An order | The size of the position, its average price and its open fees come from the account. The list no longer moves them. |
| A value into `max_equity_`, `min_equity_`, `max_drawdown_`, `max_runup_`, `win_trades_count_`, `loss_trades_count_`, `eventrades_count_` or `equity_curve_` | Read them only. For a curve of your own use `store_equity_point`, `last_equity_point` and `replace_equity_point`. | A run works these figures out when they are read. |
| `sampled_max_runup`, `sampled_max_drawdown` of a trade or an open lot, `TradeLedger::sampled_max_runup_at`, `sampled_max_drawdown_at` | `sampled_max_runup_pct`, `sampled_max_drawdown_pct` | They hold percentages; 1.16.0 kept money. |
| `strategy_trail_best_price`, `BacktestEngine::trail_best_price()` | The same name, **with another meaning** | The best price since the position was opened, without any trail; `NaN` while nothing is held. The member `trail_best_price_` is gone. |
| `BacktestEngine::syminfo_mintick_` | `syminfo_.mintick` | In a class built on `PineStrategyHost` the old name still works. |
| `BacktestEngine::slippage_` | `NativeRunSpec::slippage_ticks`, or `PineStrategyConfig::slippage` for a script | Nothing read the member. |
| `BacktestEngine::account_fx_identity_` | `NativeRunSpec::account_fx`, with 1 where the account has the symbol's own currency | A run has one rate at a time, and its host gives it there or as a curve. |
| `host_mutation_guard_inert_` | Override `guard_native_mutation` | It says what happens when a setting comes during a run. |
| A `SymInfo` that is filled by position | Fill it by name | `country`, `session_corrections` and `session_holidays` stand before `mintick` now. |
| `SessionCalendar::day_mask()` | The same name, **with another meaning**; `declared_days()` gives the days as written | It gives every weekday when the hours name none; 1.16.0 gave 0. |
| A series with bars of its own (`authoritative_bars`) and a price in them that is no finite number | Leave that bar out | The setup refuses it. |
| A converted strategy that a C++ host runs with `SymInfo::mintick` at 0 | The price step of the market | The run ends with an error that names `Market::tick`; 1.16.0 ran it without rounding. |
| `WindowCacheCapacity::pages`, `CacheDefaults::ta_history_pages` | `kKeepResident` to keep everything in memory | Both have a limit by default now. |

### Other C++ names

| You wrote | Write now | Why |
|---|---|---|
| References from `stream_order_action_at` or pointers from `output_event_at` | Store the returned value, and test the optional event | The engine keeps no copy for you. |
| `native_order::LimitPenetrationPolicy`, `stage_limit_penetration_policy` (only code built with the engine's own sources reached them) | The order words `limit_distance_at_opening` for `require_at_open` and `limit_distance_behind_stop` for `for_activated_stop` | The second holds for every stop-limit of the run. |
| A record from `DrawingArena::at()` or `pf_require_live()` | Keep the holder and use `*` or `->` | It keeps the record alive. |
| `pine_random`, `deterministic_random` | One `math::RandomStream` for each place that draws | Each execution takes the next number. |
| `BacktestEngine::session_template_knows_early_close()`, `runtime_context_early_close_completes` | None | The engine handles early closes. |
| `PineRiskState` fields `max_drawdown`, `max_drawdown_percent`, `max_intraday_loss`, `max_intraday_loss_percent` | `drawdown.amounts`, `intraday_loss.amounts` | The first amount is money, the second a percentage. |
| `native_order::WorkingRequestCore` and its types | Send orders through `NativeStrategyHost` | The class is the engine's own now. |
| `#include <pineforge/native_calc_point.hpp>` | None. Take the include out. | It named the points of a schedule that no program could ask for. |
| `class BacktestEngine;` or `friend class BacktestEngine;` in a file of your own | `#include <pineforge/engine.hpp>`, and `friend class pineforge::NativeStrategyHost;` | `BacktestEngine` is another name of `NativeStrategyHost` now and no class of its own. |

Gone without a word to write in their place are more names: headers and records of the Pine adapter, its test hooks and the CMake option `PINEFORGE_PLACEMENT_AUDIT`. The change log lists them, most of them under [Names and defaults in the C and C++ headers](../../CHANGELOG.md). A program reads its waiting orders with `native_working_requests()`, and those of a script with `strategy_pending_order_get`.
