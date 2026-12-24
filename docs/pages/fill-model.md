# Order execution model {#fill_model}

This page follows an order from its call to its trade: who decides that it
trades and at what price, who books it, and what a calculation sees of it. A Pine
script and a program in C++ or C go the same way, through one order machine, one
book and one account.

[The order machine](@ref order_machine) has the rules in full; "rule 13" on this
page is the rule of that number there. [Native engine](@ref native_engine) has the
calls, the settings and the events of a program.

## Who does what

- **The script or the program** sends, changes and cancels orders.
- **The order machine** holds the waiting orders and the open lots. It decides when
  an order trades, how many units and at what price, and which lots it closes.
- **The account** says what an order may cost. It looks for missing money and for a
  risk limit that is reached, and can send an order of its own: a margin call, or
  the close that a limit asks for.
- **Settlement** books each fill: the closed trades, the lots and the fees
  ([settlement](@ref native_settlement)).
- **The Pine adapter** turns a script's calls into orders and gives the machine
  TradingView's rules as settings. A program names its settings itself, in
  `NativeRunSpec`.

## From the call to the trade

1. **The call.** A script sends an order with `strategy.entry`, `strategy.order`,
   `strategy.close` or `strategy.exit`, a program with `submit`. The order has a
   side, a size, a kind of price and perhaps a group. A call that can't stand
   places nothing. [Market admission](@ref market_admission) tells what a script's
   call is asked.
2. **The wait.** An accepted order is not a trade yet. It waits until it trades,
   until it is cancelled or replaced, until its group ends it, or until the lots
   that it was to close are gone. An order can also wait for another one to trade
   first, like an exit that is sent together with its entry.
3. **The way of the price.** A bar is walked from its open over the nearer extreme
   and the other one to its close (rule 1). With smaller bars each of them is
   walked like that. In a live run each print, or each new state of the chart, is a
   price.
4. **The turn.** At each price the orders that it has reached have their turns
   (rule 13). A script's orders go by their kind: the buys at market and the buy
   stops, then the sells, then the limits one by one. A program's orders go one
   after the other, as they were sent, unless it puts some into one batch or gives
   its orders at market ranks.
5. **The last question.** A script's order is tested for money at its call. At its
   turn its price is tested once more, a limit's only where it gets the price of the
   print and not its own, as at an opening (rule 20). A program's order that would
   open is asked at its turn for the money, the caps of the run and the risk limits,
   and the program can refuse the fill itself (`validate_execution_precommit`). An
   order that is refused here ends without a trade.
6. **The fill.** An order trades all its units at once. Only a program's close that
   names its lots can trade again, when more of them open. An order first closes lots
   of the other side, and what is left opens a new lot (rules 15 and 16). A close for
   more than is held takes what is held, also when it names more than the book can
   count.
7. **What follows.** Settlement books the fill. The others of its group end or lose
   units (rule 14), the orders that waited for this one start, and a new lot gets
   its exits. Then the next order has its turn.
8. **The look of the account.** After each lot that a fill has booked, and behind the
   orders of an opening, an extreme or a close, the account looks for missing money
   (rule 21). A program's account looks behind the whole fill, unless the run has
   `looks_after_each_lot`. When a risk limit is reached, rule 22 says what still
   trades.

## At what price

| Order | When it is reached | The price of its trade |
|---|---|---|
| Market | at its first turn | the price there, with slippage |
| Stop | when the price comes to its level | its level on the way, or the opening's price where a bar opens beyond it, with slippage |
| Limit | when the price comes to its level | its level on the way, or the better price where a bar opens beyond it |
| Stop-limit | its stop makes it a limit, and it stays one | as a limit |
| Trail | from its start on, its stop follows the best price at a distance | as a stop |

Slippage is a number of ticks against the order. A script's level stands on a tick
of its symbol. In a program's run `price_grid` says how a level between two ticks
counts. A run can also ask that the price goes some ticks beyond a limit before the
limit is reached (rule 13).

A program has two ways to have a say in this. For an order whose size is still open
it names the units at the turn, and it can name the price too
(`resolve_execution_terms`). And `execute_current` trades a market order at once, at
the price at which the program is called.

## What a calculation sees

A calculation sees every fill before it: in the position, in the lots, in the
account and in the list of trades. An order that it sends has its first turn after
it. Behind the closing calculation that is the next opening, unless the order or the
run asks for a trade at that close (rule 3a).

- **A script** calculates at the close of every bar. With `calc_on_order_fills` it
  also calculates at an opening or an extreme, once for all the fills up to there,
  and at the close of a smaller bar (rule 3). It then reads the whole bar: high, low,
  close and volume are the final ones, even at the opening (rule 23). With
  `calc_on_every_history_tick` it calculates at every opening, extreme and close, and
  the bar shows only what has been so far (rule 24).
- **A program** says in `NativeRunSpec::calculation` what it calculates on: the
  close alone, each fill, each halt of the way that had fills, or each point. It
  hears of every fill in `on_native_applied`, before the next order has its turn, or
  with `fills_told_at_next_price` at the opening, the extreme or the close behind it,
  and `native_events()` tells what became of each order. A hook inside a bar gets
  the whole bar; `current_partial_bar()` answers the bar so far.

On a live bar both see the bar as it is at that moment.

The orders that wait can be read as well: a script's with
`strategy_pending_order_get` ([live surface](@ref live_surface_pending_mirror)), a
program's with `native_working_requests()`.

## A script and a program

| | A script | A program |
|---|---|---|
| Name of an order | Its id. An id has one working order: the same call again keeps it, another call takes its place (rule 5). | The handle that `submit` returns. The label is only a text. |
| Size | Whole steps of the symbol (rule 18). | Units of 0.00000001, or larger ones where a size needs the room. With a `quantity_grid` a size has to be whole steps. |
| Money | Ten significant digits (rule 17). | Plain `double`s, or ten digits with `ten_digit_money`. |
| Turning the position | `strategy.entry` adds the units that the other side holds (rule 4). | `Transact` closes first and opens with the rest. `ReverseTo` names the position that it leaves. |
| Exits | `strategy.exit` covers every lot of its entry, later ones too, with an order for each lot (rules 9 and 10). | A child of the entry, a bracket, or a close that names its lots: one order for all of them. |
| A close whose lot another fill of the same round has taken | It keeps its units and can open the other side (rule 13). | `Reduce` and `Flatten` never open. A `Transact` of the same units does. |
| An exit whose lot an earlier fill has cut | It gets the units that are left and goes behind the orders that wait (rule 11a). | A close keeps its place and takes what is left at its turn. `reprice` at the same price, called in the notice of that fill, sends it behind them from then on. |
| Slippage of a limit | None. | Like that of a stop, but never beyond its level, unless the order has `fill_through`. |
| Margin call | It waits for the next round and trades there like an order at market (rule 21). | It trades at the price at which the account finds it. |
| A limit of the account is reached | Everything is closed, and new calls don't trade (rule 22). | New openings are refused. With `FlattenAndBlock` everything is closed too. |
| Trading behind the closing calculation | A margin call that waits, a close with `immediately`, and every order with `process_orders_on_close` (rule 3a). | Orders at market, with `NativeCloseExecution::AfterCalculation`. Those at a price as well in a run of prints, or with `priced_orders_on_close`. |
| An order at market that is sent inside a bar | It trades at the opening or the extreme at which the script has calculated (rule 2). | It waits for the next opening, or for the round behind the closing calculation. With `market_trades_on_the_way` it trades where the price stands. |
| The chart's own open and close, where its smaller bars have other prices | Orders trade at both (rule 1). | No order trades at either, unless the run has `chart_open_and_close_trade`. |

The last three rows name words of `NativeRunSpec::order_rules`. It has others for the
slippage of a limit (`limit_without_slippage`), for a margin call that waits
(`account_closes_wait`) and for the calls behind a limit that is reached
(`risk_limits_stop_calls`). With them a program takes a script's way there.

[PineScript to native C++](@ref pine_to_native) sets each word of a script beside
the setting or the call of a program.
