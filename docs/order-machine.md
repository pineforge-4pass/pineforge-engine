# The order machine {#order_machine}

This page describes the rules the engine follows for a strategy's orders, from the call to the fill.

The machine does not depend on any strategy or on any language.
Pine maps calls to events. No pattern of Pine calls shapes the machine.

## States

There are **6 states**, two each for an order, a lot's exit and a standing instruction.
Each one is here because a machine without it gets a case wrong. Nothing else is a state: a live bar's close has no new state. Where orders trade behind the closing calculation, that close has one point more, behind the calculation (`Run::closing_print` in `src/order_run.cpp`; for a native run `NativeExecutionConsumer::close_bar` in `src/native_execution_consumer.cpp`, a bar finalized early included).

| State | Why it exists | Rule |
|---|---|---|
| Order working | An identical order called again on a later bar keeps its place ahead of a rival and only takes the new comment. | 5 |
| Stop-limit armed | After the price leaves the stop, a return to the limit can fill without touching the stop again: a reached stop-limit stays a limit. A stop over a set of openings that has traded and waits for more of its lots is met for those as well. | 5, 13 |
| Exit working | Each lot can have a different claim, and a stop and limit with independent places and reductions. | 10, 11 |
| Exit asleep | A close silences the exits of its lots, also when it then does nothing, without losing the plan that can trade after a cut. An exit that wakes gets a new order at the back of the queue. A close at a price that is an order sleeps while a risk limit leaves it no units. | 7, 10, 11, 22 |
| Instruction covering lots | An exit covers the open lots of its entry and every lot of that id that opens later, until no lot is left. | 9 |
| Instruction waiting | An exit sent while no lot of its entry is open waits for that entry, and can fill as the lot opens, though the position was flat at the call. | 9 |

An instruction waits until a lot of its entry opens; then it covers that lot and each later one as it opens. A close at a price is an order. It meets the lots held at its own turn, also those that its own batch has opened before (rule 13). With nothing held at that turn it ends; one for named purchases waits for them.

## Marks

There are **7 marks** across the book, the run and the account.
A mark is a fact the machine remembers inside a state. Each one is here because a decision depends on it.

| Mark | Why it exists | Rule |
|---|---|---|
| Trail started (`best`) | A trail has no stop before it first looks at a price at its start or beyond; from then on it keeps the best price it has seen. The same return price can hit a stop after activation but not before. | 12 |
| Start visited (`halt`) | Each trail start makes one pause of its own, the first time the price is there. A younger trail inheriting a spent pause must not give the orders another turn at that start. Behind a spent pause only the chart's own price starts a trail, at a call too. | 2, 12 |
| Limit passage (`first_leg`) | On the first calculation after a limit's placement the first leg of the path is a jump and the later legs are continuous: a limit reached on the jump is booked at the jump's end, and a limit that a continuous leg runs through is booked at its own level, as on TradingView. A limit that has rested through an earlier calculation is booked at its own level, on the first calculation whose path runs through it. So is one that has waited for a live bar: it pays the open if the bar's first trade reaches it, and its own level from the bar's first state on, as on TradingView. A new limit can take the jump's destination while a resting limit at the same trigger books its own price, so an order and each working exit leg remember their first passage, with their level and not with their units: when another order cuts its lot, an exit gets another turn, but it has waited as long and has met its price in the same place. A stop-limit's limit starts its passage at the point where its stop is reached, so the jump that reached the stop is not its own. | 13 |
| Exit id spent on a lot | After an exit has filled on part of a lot, another call with that id does not trade on that lot again. A later lot of the same entry still takes the exit when that lot fills, sized on that lot. | 10 |
| Margin call waiting | A sale due at the next opening still trades in queue order even if the account has recovered. Its order says that the account has sent it, and so does each exit that it makes. Its key is its name, like that of any other order. | 3a, 21 |
| Fill since calculation | A fill along the way can cause a calculation at the next pause, while one after the closing calculation cannot carry into the next bar. | 2, 3 |
| Trading stopped | A risk limit that is reached blocks new calls, while orders already waiting can still fill. | 22 |

### Not states

These are values that a rule reads. They change what happens, but they need no state and no mark:
- an exit leg with a distance but no price: the leg is there and has no level (rule 12);
- a close at a price that has met none of its lots: it has no side until its turn, and there the lots held say it; a trail that names units and a stop or a limit that names its lots have theirs from the call (rule 13);
- a script's trail offset of less than one tick either way: it is no distance, so the stop stands at the best price and the next round at that price fills it (rule 12);
- an order price of 0, or below 0, at sizing: no size, or mostly one below zero, which stops the script (rule 18);
- a size given in the call, a cash amount or a percent of equity: each is a way to give the size (rule 18);
- the id of a close: a name made from the call's place in the script, the same on every bar (rule 5);
- a symbol fact that the data leave out: one fixed rule fills it the same way for every symbol;
- market, strategy and run settings: values, as the section below says.

## What the machine keeps between prices

- The open lots, oldest first. Each has an id, its side, signed units, the units that opened it with their sign, a booked price, exits in order and spent exit ids.
  The units alone don't tell the side. A long lot of -2 and a short lot of 2 change the position alike, but beside a long lot of 12 a sale of 14 also ends the long lot of -2 and opens 4 units short (rule 16).
  Under FIFO also the lots of the list of trades, each with its units left. There the oldest lot goes first, whichever lot the order has taken (rule 15).
- Working orders, each with a key, its units and those of its call (rule 4), its price as sent and on the ticks, queue place and a target that distinguishes a plain order, an entry and a close with a scope: every lot, one opening's, or those of a set of openings.
  An entry is called with 10 units, then a buy of 4 in its group takes 4 of them. Called again with 10 under a position cap of 10 it gets 4 units. Counted with the 6 it has left it would get 8 (rule 4).
- The orders that wait for another one to open, by the number of that one and in the order of their calls. Until it opens, such an order has no place, joins no group and counts for nothing. It gets its place at that opening, before the program hears of the fill.
  It is no order yet: no price is asked for it, nothing in the market changes it; a state is what a working order or exit can be in.
  A script's exit is not one of them: it is an order from its call on (rule 9).
- The book: the lots as they would be if the market orders of this calculation had filled already.
- The cover list holds standing exit instructions, including closes and the margin call's market exit under ANY.
  Each exit keeps its plan, the last call's terms, each order's record (rules 10 and 11) and for each price the call that made it (rule 9).
- The table of names as it grows, and the groups found by name and kind.
- Each trail's best price, of an exit for each lot and of a trail that is an order of its own once on the order, and the start pauses its call has had. Between a pause and its second round also the orders that the way there has run past unseen (rule 1): a fact of the way, no mark of an order.
- In a run that numbers its prices, as a native run does, where the way stands: the number of the price at which it ends, whether it goes down and whether it has halted before its end. Calls and prices have their numbers from one count there, so a call with a later number than this price was sent on the way to it.
  An order that another one's fill has armed keeps the number of the price where that was, and so does a trail of its own that counts the price at its call. As soon as the way leads to the next price, this number says nothing more (*The first turn of an order at a price*, below): a fact of the way too.
- Closed results, fees paid, the account's last price, the waiting margin call and how many numbers the calls have taken. For the risk limits also the highest equity, the day's base and order count, the equity at the end of the last day, the run of losing days and the day on which each limit was reached.

If the same position, orders, money and price lead to different actions later, the machine remembers only what tells the two cases apart.
A market, strategy or run setting is a value. How Pine expresses it belongs in translation.
A case without an explanation stays open and gets no flag or state of its own.

## Inputs and events

The machine takes events in order. Pine supplies names, sides, prices, quantities and settings.
The machine treats each id as a name.

A host can supply a settings override. A risk call does not send one (rule 22).
The engine treats this **settings override** as an input event.
This is an interface decision: a Pine run never changes a setting.

A FIFO close stays one order (rule 7).
The event adds no state.

**What a run chooses.** Brokers treat orders, margin calls and risk limits differently, so the run says how it wants them. These values stand in one table, `NativeOrderRules` (`include/pineforge/native_run_spec.hpp`), and every caller may set each of them.
A script's run has them all on, `free_side_shut` only where the symbol's `minmove` is even (rule 19). Any other run has them off unless it asks for them.
The rules below describe a run that has them on. What holds without one of them stands beside its name.

**Tick tables.** Every order price and tick distance uses the declared tick, even across a change of band (rules 1 and 13).

This rule is stated for Pine's single band with the declared tick. How prices count on a grid that a native application supplies at the start of a run stands behind rules 12a and 12d below.

## The Pine mapping

A Pine script never sends a settings override.
`strategy()` declares settings as constants, so the script keeps its initial settings throughout the run.
Changing a property restarts the script from the first bar.
Calls to `strategy.risk` follow rule 22 and do not send an override.

| Pine | Event |
|---|---|
| `strategy.entry` | An entry. `pyramiding` limits the lots on that side. The direction and position limits can cut its size. |
| `strategy.order` | A plain order. Neither entry limit applies. |
| `strategy.close` | A close for the named entry. Each place in the script keeps its own id, `Close entry(s) order strategy.close_<k>`. Count these calls in the text from zero. |
| `strategy.close_all` | A close for every lot, always named `Close position order`. |
| `strategy.exit` | An exit for the entry named by `from_entry`, or for all entries when omitted. |
| `strategy.cancel`, `strategy.cancel_all` | A cancel by id or a cancel of everything. |
| `strategy.risk` | A direction, position or account limit. The account can send a close. |

The id Pine reports for a close is separate from the order's id.
For a named entry, `strategy.closedtrades.exit_id()` reads `Close entry(s) order <entry name>`.
After `strategy.close("")`, a close of all lots or a margin call it reads `Close position order` (recorded).
Reports and `strategy.closedtrades.exit_comment()` show this name too, or a supplied comment in its place, while stream actions carry the order's own id: `Close entry(s) order strategy.close_<k>` for a close, with k the call's place in the script's text counted from 0, `Close position order` for a close of all lots, and `Margin call <n>` for the run's margin call number n, from 0.
The label does not widen the scope.
A missing whole number counts as 0 wherever the language asks for an index.

A call is asked for its id first, then for its size or its percent, an entry and a plain order for their side last. The first fault stops the script. All this comes before the funds (rule 19) and before a limit that holds (rule 22).
An empty id stops it with `RE10131` in `strategy.entry`, with `RE10129` in `strategy.order` and with `RE10130` in `strategy.exit`, unless that exit is nothing anyway (rule 9): no lot and no waiting entry of the name that it gives (recorded), and no waiting plain order either.

Pine checks the call's own size when it makes an order. That includes a calculated size.
First the size is cut to whole steps (rule 18). Everything below, its sign too, is asked of what the steps come to.
The count of steps is a whole number of 64 bits with a sign and comes back at the other end: `2^64` steps count as 0. What comes back is the order. On steps of `0.01` a call for 184467440737095552 units is an order for 33.84, because the shortest decimal of that double is 184467440737095550. A count of 0 is a size of nothing, however large the size is as written. For a close or an exit it is none given. An entry or plain order then has no units (rule 5a). On steps of `0.01` every power of ten from `1e62` up counts as 0.
Hold against the bounds what the count of steps times the step gives in doubles. Above `1e12` units it stops with `RE10024`. Equality passes. A size of `1e12` itself passes on steps of 1, `0.25` and `0.002`; on steps of `0.00002` it comes to a hair more and stops the script. On steps of `0.00005` a size two steps above comes to `1e12` in doubles and passes too; four steps above stop the script.
A count that comes back below zero stops the script too. On steps of `0.01` 184467440737095488 units come to -16.16, and the count of `1e61` comes to `−2^63`.
On steps of 1 a count that doesn't fit stays at the greatest number of 64 bits, `2^63 − 1`, and so stops the script: `2^64` units do, and `1e100` too.
On a turn, check before adding the opposite position.
Pine refuses a negative request with `RE10024`, except that `strategy.exit`, and `strategy.close` under FIFO, take the magnitude of `qty`. Under ANY a `strategy.close` of -5 stops the script even beside a short lot of 2, while -0.000001 on steps of 1 is a size of nothing.
An infinite size of either sign counts as none given: an entry or a plain order then takes the default, with or without group cancellation, a close or an exit its percent, and without one everything in scope.

A position cap of zero or below stops the run with `RE10001`. A negative literal fails compilation with `CE10039`.
For a positive cap, take the shortest decimal that represents the same double.
Count the symbol's quantity steps in it. Read the low 64 bits as a signed integer.
Convert that count to a double before multiplying by the step. Apply rule 4 to the result.
On steps of `0.01` a cap of `2^64` units is one of 384, and one of `2^64 − 2048` units is one of -1616. At `1e62` the count comes back as 0, and no entry opens anything. A cap below zero gives the first entry units below zero (rule 16).
On steps of 1 a count that doesn't fit stays at the greatest number, so there only the `1e12` units of rule 4 hold (derived).

For example, a limit or profit set to positive infinity can fill at the next open.
With a matching lot or waiting order, an overflow in `trail_points × tick` counts as an omitted distance.
A finite negative distance counts as given. A missing `trail_offset` counts as zero: from its start on such a trail has its stop at the best price itself (recorded). A negative one puts the stop as many whole ticks beyond the best price, on the winning side, and one without an end counts like a huge one. The market has passed that stop unless it opens farther out: the exit leaves at the next opening in the first round, ahead of its own limit (rule 13), and its lot has not seen that opening (recorded).

If `strategy.exit` omits every price argument, Pine refuses to compile it with `CE10042`.
The Pine translator must reject the call before generating code.
No call reaches the machine.

Pine prints `na` for both an overflowing exit level and an explicit `na`, even though their fills can differ.
That label belongs to the print layer.
The machine never sees it and keeps no state for it.

## Rules

The numbered rules describe the walk through a bar, the calls in each calculation, the fills and the account.
The same rules apply across strategies. References use the numbers in this document.

## Words

- A **point** is one price the machine looks at. A **pause** is a point where the trails and the account look too.
- A **round** is one pass of fills at a point (rule 13). A **batch** is the orders that were sent together.
- A **lot** is what one fill opened and still holds. The position is the sum of signed lot sizes.
- **P** is the book's signed size and **N** its number of lots. A projected fill changes the book before it changes the position.
- An **exit** is one place in a lot's list. Its **claim** is what its plan can take after earlier plans. Its **grant** is what the book allows of that claim. Its standing order may have fewer units after a group cut.
- The **queue**: every price of every order has a place in it. “Goes to the back” means it gets a new place behind all others.
- **FIFO** and **ANY** are the two values of `close_entries_rule`.

## The way through a bar

**1. The path.** A bar is walked from its open over the nearer extreme and the other extreme to its close.
The low comes first when `open − low ≤ high − open`. Use the chart's own prices in double arithmetic.
On each move visit the working prices and trail starts in the order the path meets them.
Look up the next one again after each visit. An open that gaps past a price does not visit it.
On each look take the nearest waiting stop, the nearest waiting limit and the nearest start of a trail, and go to the nearest of the three.
If the nearest stop or the nearest limit is exactly 0, no order of that kind is seen on that step. A stop-limit that waits for its stop is one of the stops. For a limit that needs extra ticks (rule 13) that is the place where it is reached, not its own price.
Without `zero_level_unseen` an order is seen at 0 as at any other level. One that keeps its prices (below) always is, and hides no other one.
What the way runs past unseen has its turn behind the first round of the next point it reaches: at a pause in the second round (rule 2); at another order's level, and where a live leg ends, right there. It has it right there, too, where a trail was to start at just this pause and its lot has gone in that first round (derived). A stop fills at that point's price, a limit at its own level. The first round takes what the price meets at this very tick and what those fills bring into being: the exit of a lot opened there, or an order that its group has lowered there, since it has a new place. Such an order fills at once, a limit too at the price here. A pause without a second round, at a smaller close or at the chart's close, gives no turn to what has been run past: from the next opening on it is an order like any other. With `process_orders_on_close` it fills behind the closing calculation, at the price there.
An order whose level the bar opens beyond fills at that open, also at 0.
Measured for stops, limits, stop-limits and trails. The turn behind the first round is measured at an extreme and at another order's level. It is derived at the closes, for an order lowered or made there, and where a live leg ends.

With the magnifier, skip empty intervals in which nothing traded.
Jump from the preceding smaller close to the next actual smaller open.
A resting stop crossed on the jump fills at that open, before slippage.
So does a reached stop sent at the preceding smaller close.

**Prices on ticks.** Pine supplies one band with the symbol's declared tick, `syminfo.mintick` or `minmove / pricescale`, for the whole run.
Neither the first opening band nor a change of band replaces it.
For a fill at a bar print, a price of the chart goes to its nearest price unit first and that unit to its nearest tick: `floor(round(raw / (1 / pricescale)) / minmove + 0.5)`. Divide by `1 / pricescale`; multiplying by the scale can miss a half. A half goes away from zero in the first step, so −7.5 units count as −8, and up in the second, below zero too. Without a price unit there is one step, `floor(raw / tick + 0.5)`. A program's grid counts a half away from zero (below). With units of 0.125 and a `minmove` of 2, 1.100 counts on 1.25; one rounding would give 1.00. Above zero only an even `minmove` tells the two apart. Measured for openings, for the extremes that reach a stop, a limit or a trail, for default sizes and for the open profit. `math.round_to_mintick` rounds once, a half away from zero, below zero too.
Pine reads `count × tick` in double arithmetic. Where a tick is several price steps, it reads the number of steps times `1 / pricescale`: 100.05 on ticks of 0.05 is `10005 × 0.01`, and `2001 × 0.05` is the next double above. On this page `count × tick` stands for that price too, except for a level and a trail's best price, which keep the product with the tick. Keep the last bit when comparing a trail's best price (rule 12d).
Put every finite level, a stop, a limit or a trail's start, on its tick by rule 12a. Count the bar's extreme in whole ticks too, like the price of a fill.
Compare those tick counts to decide whether the order was reached. This applies whether the product rounds above or below the written decimal. One tick short does not count.
Buy stops and sell limits fill when the high reaches their tick; sell stops and buy limits fill when the low reaches theirs.
A raw price comparison can miss fills in either rounding direction.
An order can keep its prices as they were sent (`Instruction::as_sent`). Those that a host sends beside a script do, the script's own never. A level that names a tick is compared as above. One between two ticks works from there on: the way halts at it for such orders alone, and every other order has its turn at the next tick. What such an order pays goes on no tick, and 0 is a price like any other for it (rules 1 and 12b).
Rule 13 covers a level that overflows.
Mark the account at `count × tick` (rules 1 and 17); an account without a tick takes the price as it is. Use the raw chart prices to choose the first extreme and update a trail's best price at a print (rule 12b).

Keep fractional distances until the level is found, except for the trail offset (rule 12).
For `profit` or `loss`, first form both products in double arithmetic: the entry price is the lot's entry tick count × tick, and the distance is the requested number of ticks × tick.
Add the distance to the entry price or subtract it, then count the result like any other exit price.
Multiply the tick count by the number of price steps per tick to get a signed 64-bit whole number.
If the host supplies only a tick, use one step per tick in this product.
For an exit's finite limit or stop, multiply the count by the price step and count the result again.
With a declared scale, compute `1 / pricescale` as a double first, then multiply by the count. Dividing the count by the scale can change the last bit.
Huge sums and products wrap at 64 bits, so the level can change sign. A trail's stop does not wrap: beyond that range it stays the number it is. Without `levels_wrap` every level beyond the range stays the number it is.

There is one allowance. It needs the symbol's `pricescale` and `minmove`.
With only `minmove` and a tick, divide `minmove` by the tick to get `pricescale`.
If neither field is supplied, the scale is missing market data. The tick alone cannot identify it.
With only a tick, the engine estimates the scale as 10 raised to the number of decimal places in the tick's shortest decimal spelling.
Count the level in scale units: `y = price / (1 / pricescale)`.
Let k be the last tick passed, a multiple of `minmove`.
Going up, if `y − k ≤ 0.01 / pricescale`, keep k. Going down, use `k − y`.
Compare the difference in doubles, including equality. Subtracting the allowance first can lose the deciding bit.
Below zero, count the size of the level in the same way, for the same direction of the price, and turn the sign.
Between two ticks it then stands on the lower one if a rising price reaches it, and on the upper one if a falling price does.

**Rules 12a and 12d.** The machine holds a level as its count of ticks.
For stops and limits on decimal grids with `minmove` equal to one, the trade export books `count / pricescale` and Pine reads entry prices as `count × tick`.
Reaching is decided on the count: an exact touch reaches under either spelling, with no extra tick.
Any distance required by rule 13 still applies.

**A program's grid.** In a script's run every level stands on a tick. A program's run has raw prices, and one setting says how a price between two ticks counts for the orders that wait (`Market::levels`, from `price_grid` and `grid_rounding`): as it is, as the nearest tick, a half away from zero, or as the next tick that the order asks for. The price of a fill has a setting of its own (`Market::fills`).
A level then stands on the next tick that its order asks for: up if a rising price reaches it, down if a falling one does. Below zero its size counts in the same way. The order is reached from the first price that counts as this tick, and one that needs n ticks beyond its limit (rule 13) from the first price that counts as the tick n farther on.
With a tick of 0.25 a buy stop at 100.30 stands on 100.50. With the nearest tick it is reached from 100.375 on, with the next tick by every price past 100.25.
A trail's best price is such a tick too, and its stop is counted from there.
"Price grid" in `docs/pages/native-engine.md` has the rest.

**With smaller bars (the bar magnifier).** Walk each smaller bar in turn by rule 1.
A bar without smaller bars is walked by its own four prices, in a run with smaller bars too.
Between two smaller bars the price jumps, and a smaller bar's open is an open like the chart bar's.
Compare the chart open with the first smaller open before rounding.
Equal prices give one open even at different times. If they differ, the chart open comes first.
Trails and groups act there, but there is no second round there.

Even a flat smaller bar has its open, both extremes and close. That is a choice of the run (`walk_still_sub_bars`): without it a smaller bar of one price in which nothing traded is a single point. With another choice (`exact_waypoint_execution`) a market order that is due trades at the next of a bar's four prices, after the orders that the way there has met. A script's run with smaller bars makes both.
If the last smaller close differs from the chart close, visit it and then jump to the chart close.
A stop at the smaller extreme can fill there. One passed only on the jump fills at the chart close before slippage.
Without `chart_open_and_close_trade` no order trades at a chart open or close that the smaller bars don't have. The bar begins at the first smaller open, and at the chart close only the account looks.

For example, the smaller bars are 2 minutes inside a 15-minute chart, 5 minutes inside a 30-minute chart, 10 minutes inside an hourly chart and 60 minutes inside a daily chart.
Use the minutes that traded in each two-minute interval. Borrow none.
An interval across two chart bars belongs to the second even if only its earlier minute traded.

A margin call found at a separate chart open or at a smaller close followed by an open waits for the first round at that next open.
In that round, the margin call joins rule 13's one order as a market order by its place in the queue.
A market buy or a reached buy stop fills before a waiting margin sale there.

**2. A pause.** The open, both extremes, the close and the first visit to a trail's start give pauses.
At a pause:

- a. Fill the orders reached here (rule 13), not yet those that the way here has run past unseen (rule 1).
- b. Check whether a remaining trail stands at its start tick for the first time.
- c. All trails look, also at a start whose own trail is under way already (recorded). Their stops can move. Nothing trades in this step.
- d. The account looks. Making a margin order puts every exit to sleep. Under ANY an earlier close stands before the call's own exit on that lot. Priced exits are made anew at once, behind the call's exit.
- e. The script calculates if due.
- f. Run a second round here, even if the script sent nothing. Include waiting margin orders, new orders, moved stops and what the way here has run past unseen (rule 1). Skip this round at a separate chart open and at a smaller close followed by a jump, there also for what a look has just put exactly at this price. Rule 3a decides at the chart close. Without `market_trades_on_the_way` a new market order has no turn here: it waits for the next opening or for the round behind the closing calculation.

If b finds a start, run another round at once. Repeat a to d before the script calculates. At an extreme the trails then see its raw price (rule 12d), also the one of a lot that has just opened there with its start at this tick (recorded).
Do the same after f while another trail first stands at its start here. A start alone brings no calculation. Behind all this the trails do not look again.
Other prices along a move get only a round of fills.

Trails of one call with the same start stand oldest first. Each place gets one start pause.
When an order goes, the younger trails move up and inherit the pauses of those places. An exit that a risk limit keeps without an order moves up in the same way (rule 22). The same holds where a call under the same id that names another entry has taken an exit over and ended its trail (derived).
If the older stop sells at the close that tightens the offset, the younger trail inherits its spent pause.
Jumping over a start or booking a lot there does not spend it.
A call exactly at the start in the closing calculation spends it. Inside the bar the pause still comes after the second round.

**3. When the script calculates.** The script always calculates at the close of the bar.
With `calc_on_order_fills` it also calculates once at an open or extreme if anything filled since the last calculation.
A margin fill counts. A fill on the way waits for the next eligible pause.
Fills after the second extreme share the closing calculation. What trades after that brings none.

With smaller bars, apply the test at a separate chart open, the smaller opens and extremes, and a smaller close followed by an open.
At a distinct last smaller close, fill reached orders and let the trails and account look.
There is no calculation or second round there. Jump to the chart close for the closing calculation. Equal closes share one pause.
From a separate chart open or a smaller close followed by an open, orders wait for the next open.
A margin call found there joins the first round at that open (rules 1, 13 and 21).

**3a. The close of the bar.** After the closing calculation only a waiting margin call and immediate closes trade, in queue order.
Under FIFO the waiting call is one older order. A close sent by that calculation still trades the units it took from the book.
Under ANY each lot's exits trade by the place a look last gave them. A close makes the exits on its lots anew, so there the call's exit moves behind those on other lots. The close gets what the call's exit leaves.
If that is anything, its play puts the call's exit there to sleep. A later call that makes the lot's exits anew wakes it, and after a closing calculation it trades at that same close.
Then the account looks, then all trails look. A calculation at a live state of the chart has the same round behind it, at that price, but neither of these looks (derived). The next state of the chart brings them.

With `process_orders_on_close`, run a second round at the close. Without `priced_orders_on_close` only market orders have a turn in it.
Take the pause of any trail first standing at its start. All trails look again, then the account.
Otherwise the orders wait for the next open, including a margin call sent only now.
In a native run a market order that was sent on the way can wait for that round. If it was sent before the waiting call, the call trades in that round too, at its own place (rule 13). With `priced_orders_on_close` the same holds for an order at a price that the close has reached.

**The first turn of an order at a price.** The way of a bar has three stretches: opening to first corner, first corner to second, second corner to close. Each stretch begins with a look at its first price, for every order at a price that was sent before the stretch began: one that this price has reached trades there at once.
An order at a price that is sent inside a stretch (in the notice of a fill there, or in the calculation behind it) isn't met at the price at which it was sent; on the rest of that stretch it is met only where the price comes to exactly its level, from either side, and from the next stretch on it is an order like any other. With levels on the grid the price has to come to the tick of the level, and it doesn't come to the tick at which the order was sent. A limit that needs extra ticks (rule 13) is met on a way back only where that way ends.
What a fill brings into being is asked with the price at which that order traded, and sees the way from there on: a child whose level this price has reached trades there at once. The price is the one on the way, before slippage. Only a child that is told to look behind that price alone counts as sent inside the stretch, when its entry has traded, whenever it was written.
Behind the fill of a limit that needs extra ticks (rule 13) the way goes on from the place where the distance was met, for all that this fill brings into being or wakes: with an entry limit at 100, a distance of 3 and a way from 105 to 93, a stop at 98 for the new lot trades at 97. A trail counts the 100 first (rule 12c), also one that is an order of its own and has waited for that fill: at a distance of 1 it trades at 97 as well. Without `way_on_from_distance` the way goes on from the limit's level; what stood before has had its turn up to that place. So a child with its stop at 98 trades at 98, and one with a trail at a distance of 1 trades at 99.
The hook at an opening: first the whole round of the opening, what waited from before and the hook's market orders by time of sending; then the hook's orders at a price, purchases, closes and children alike, by time of sending, at the same price.
A fill at the opening or exactly at a corner: what its notice or its calculation sends sees that price at once, where the next stretch begins. An order that trades in the look with which a stretch begins is inside that stretch already: what its notice sends is met on the rest of it at exactly its level, or from the next stretch on. What a notice sends at the end of a stretch, at a corner or at the bar's close, has a look there, as at every halt on the way: a close takes the lots that are held or ends, and a trail without a start begins with that price. What the notices of that look send has the next one, until a look sends nothing more. The same holds for the notice of an order that trades where a stretch begins. An order at a price waits for the next stretch.
Behind the closing calculation the run says which orders have a round: market orders alone, or every order (`priced_orders_on_close`, as in a script with `process_orders_on_close`). An order at a price that has none there, also a child whose entry trades there, has its first turn at the next opening.
A run fed by prints: every print is a price for what was sent before it.
A script calculates only at a pause, so none of its orders is sent inside a stretch. With `fills_told_at_next_price` none of a program's is either: it hears of all fills of a stretch where that ends, calculates there, and the account looks there.

## The calls

**4. Units of an entry or a plain order.** An order's own size is fixed at its call and cut down to whole quantity steps. See rule 18 for default and explicit sizes.
`strategy.entry` trades its own size q plus |P| when P is on the other side.
Sizing reads the free units as they stood when the calculation began, after the plays of the orders already made in that calculation. Units an already-issued call holds while it waits are not subtracted here; only the position cap below counts the order that a call corrects.
On its own side it gets nothing once N reaches the `pyramiding` limit. The first entry on a side is always allowed; the setting counts from there.
Check the funds before this limit. Neither the lot limit nor the size is worked out again at the fill.
Several priced entries may therefore trade in one bar.
At a limit of one lot, the engine refuses a priced addition called before a close. Calling the close first can free the place.
A same-side retry while still at the limit fails with either id.

Ask three questions for an entry, in this order. Does the direction limit bar its side? An entry on a barred side only ends the other side; the cap isn't asked. Has its side reached the `pyramiding` limit? Then it places nothing. Otherwise it gets the smaller of its own size and `cap - |P - older|`, with P counted on the entry's side, also when its own size is 0.
The cap is the smaller of `1e12` units and the translated position cap. So a second entry that would bring the position over `1e12` units gets what is left up to there (recorded). `older` is the order this call corrects: the same id, function, kind of price and group, the group by its kind and its name, for orders at market by the name alone. It counts with the signed units of its call, closing part included, whatever its group has taken from it since. Without such an order it is 0. When P is on the other side, the entry opens at most the whole cap and the closing part comes on top, so the whole fill can be larger.
At 0 nothing is placed and the older order goes. Units below 0 are no sale: the entry keeps its side and its name and opens a lot of that size, below zero (rule 16). The money is asked for all that would then stay held (rule 19). Called again under its id, such an entry goes by rule 5 like any other (recorded).
A plain order trades its own size without these entry limits.
Below a step either call has no units of its own. An entry against P still closes it.

**5. One id, one order.** Among entries, plain orders and FIFO closes, each id has at most one working order.
The orders of individual exits belong to their lots.
First check the side. If an entry or plain order would change the side of a pending order under that id, refuse the call.
Pine stops with `RE10028`. Cancel first or use another id.
Suppose the script changes the requested side on a later bar while the order still waits.
Pine refuses the change on a working limit and an unarmed stop-limit for `strategy.entry`, and on an armed stop-limit for `strategy.order`.
Rule 5d leaves the waiting order untouched. The error ends the run before any later fill.

Otherwise judge each call like a new one:

- a. **No units:** place nothing and remove the older order. Rule 7 covers closes. A call with the function, the kind of price, the group and the group name of the waiting order changes that order. Any other call takes it away first and is a new order. That is asked before funds and before any limit. When the change is refused, for funds or by a limit (rule 22), the waiting order stays as it was: price, units, place and any progress past the stop.
- b. **Same function, group, prices and units:** take the new comment and keep the queue place, even on a later bar. The units are those that are left of the order: one that its cancel group has cut is made anew with all its units, at the back (recorded). The alert text goes with the comment. A stop-limit whose stop was reached stays a limit. At market the group name must match the previous call's too.
- c. **At market again in the same calculation, with the same function and group name:** correct the order without asking the lot limit again. Play only new units less old into the book. A positive difference buys, a negative one sells, whatever the order's side. So a purchase of 6 that is corrected to 4 beside a short lot plays a sale of 2. Different units send it to the back. A close still favours the lots named by the first call.
- d. **Anything else:** make a new order for its full size at the back. Remove the old one. Its cancel group goes too unless the new order has units and the same function, kind and group.

After a fill, with no order waiting under the id, the other side is a new order at the back.
In either direction after a limit or stop-limit fills, a tied order already on the new side fills first.
A held lot does not prevent this. An entry reverses by rule 4. A plain order trades the request alone.

Rule 5d also holds inside a calculation: a second priced call of an id with other units or another price goes to the back, and changing them back does not bring it forward. The comment follows the last call.
Changing sides under a pending id stops the run with `RE10028` for both `strategy.entry` and `strategy.order`.
This applies to a market order still waiting in its own calculation, a plain stop, a limit and both armed and unarmed stop-limits.
Pine also refuses the change for a waiting limit, stop or stop-limit in the recalculation after a fill at the open.
Changing the side also fails when switching between `strategy.entry` and `strategy.order` in either direction. This applies to market calls in the same calculation and stop calls in separate calculations.

When the entry limit leaves a stop with no units, no order waits under its id (rule 5a).
A call on the other side places a fresh order, whether it comes in the same calculation or on the next bar.
An older order tied at that price fills first.

**6. Into the book.** Play a market call into the book at once, as if it had filled.
Use the oldest lots first, except that a close takes the lots of its id first.
Under ANY it takes its own lot first. Any excess opens a lot in the book. What a close has left over there isn't one of the lots it goes to first when it is called again (recorded).
The exits of every lot that loses units in the book fall asleep.
What an older order played stays in the book when that order goes.
A priced order is never played, even if the price has passed it.

An order that a host sends beside the script is never played either: no call counts on it before it has traded. When it trades, measure the script's calls that still wait again, as if it had come before them, also those that a round has collected (rule 13). The part of an entry that closes follows the position. It opens the units that its call asked for, as far as the limit on the position leaves room for them from there, also where that position was opened behind its call. Both numbers are those of the call: a size in cash or in percent of the equity is worked out once, and a limit that the script has set since doesn't count. An entry that `pyramiding` refused at its call stays refused, also when such an order has made room since. An id that the calculation has called more than once is measured call by call, and an order at market whose place a later call has taken plays again as it did (rule 5). So an entry that is corrected has the units of its last call alone where the first one closes the rest. If both now come to the same units, it has the turn of the first one, else one behind the calls between them. A close that it has called twice under ANY still trades nothing, since the first call has taken all in the book. An exit gets the units that the calls ahead of it leave, no more than is left of its lot, and nothing once that is gone. One at a price sleeps where a call behind it takes units of its lot. Both hold on a lot that this order has opened, too. At a price it keeps its turn with fewer units. Its call stands on if it could be made now (rule 9). A host can turn the position with two orders, too: one takes the last lot, and the next one opens. If both trade at once, or in one round with no order of the script between them, an exit of every lot stands on the new lot as behind a single order. Under FIFO a close by name keeps the units of its call and takes at most what is held. `strategy.close_all` takes all that is held now, under ANY also the lot that this order has opened, at the turn of its own call.

A host can call in the middle of a round: in the notice of a fill, while the round has other orders to trade. Such a call trades behind all of them and counts on none of them, only on the open lots and on what was called there before it. Behind each fill that comes before its turn, measure it again in the same way. A new entry or plain order takes away the order of its id that has its turn there, also one on the other side. If the call makes no order, the older one stays. A close takes none away. Among themselves these calls do what the calls of one calculation do. So what one has played stays in the book when a later one takes its place, until a cancel. The second call of an entry has its own units alone, whatever the older orders leave. An exit called for the same entry and the same units at another price loses the turn that the round has given it. Any other one keeps it and trades the units that it had. A limit gets its turn only behind the others (rule 13), and until then a call changes it on its lot. If an exit of an entry trades before a close by that name, its units are no longer the close's, as far as the entry has no others. Until the older orders have traded, no such call and no cancel changes another exit. Then the look comes that they bring in a calculation: behind a cancel, and where an order at market was taken away, at every lot, else at the lots of the exits that were called. What can trade at this price after that look has its turn there, ahead of these calls. When the round is over, look at these calls once more, as if they were made then: an entry beyond the limit on entries goes, and the exits that were called before them fall asleep on the lots that they take, behind a close also those that were called after it. Under ANY only this look at a close puts the other exits of its lots to sleep, and it makes them anew like the call of a calculation.

Reset the book to the open lots at the start of each calculation and after a cancellation as in rule 8. A live state of the chart at which the script doesn't calculate leaves the book as it is.
Reset it also when a margin order is made, and when the close of a limit is (rule 22; recorded). Finding a shortfall alone does not reset it.
Under ANY, then play the margin call's market exits into the book as for a close of all lots (rules 7 and 21).

**7. Closes.** A close's scope is the open lots of the entry id it names; for `strategy.close_all`, every lot.
All exits of the scope's lots fall asleep, also when the close then does nothing.
Only lots that are really open count, not what the list of trades shows (rule 15). For a lone negative lot, FIFO makes one order sized from P; ANY places nothing. Below one step, use `qty_percent` if given, otherwise everything in scope. When the call names no size of a step or more, a `qty_percent` of 0 or less, or above 100, stops the script with `RE10025`; beside such a size it isn't looked at.
At exactly one step, use the given quantity.

- **FIFO:** make one order. Take the least of the request, the scope's holdings and what P still shows on that side. A share uses the combined holdings left, with at least one step. With no units above zero, or fewer lots in the book than in scope, do nothing and keep any older close. The close takes priority over earlier exits.
- **ANY:** use a market exit per lot. With no lot of its scope open it does nothing and waits for none. Otherwise rules 9 to 11 hold for it, so it also closes a lot of its scope that opens later, until the call ends. Put it after earlier closes but before priced exits. A quantity applies to each lot. A share uses that lot's opening size. Play it into the book when called, woken or born. Play only the difference on a change of size. It does not put itself to sleep or put the other exits to sleep at the lot's birth. A later close puts an older one on the same lots to sleep like any other exit there, also one that names no entry (recorded).
- **Immediate close:** at the bar close and at a live state of the chart it trades by rule 3a. Without units then, it waits for the first calculation that gives it some. In a calculation after fills it is a market order like any other. Without units there it stays immediate: if the calculation at the bar close gives it some, it trades at that close.

Under FIFO a large request can be cut to a smaller holding before the size check.
For an exit, including a close under ANY, an oversized quantity stops the script when an order is made for a held lot.
A computed percentage close or close of all lots above the bound stops it too.

A pending limit entry with the same id neither delays nor resizes a close, in either call order.
With calculation on every historical tick, the close trades in the second round at the open or extreme where it is sent.
Under FIFO the list of trades shows a close for one unit at the oldest lot, whichever lot the order has taken it from (rule 15).
A close of all lots takes every lot.
Under FIFO, with one lot held: when a smaller entry on the same side stands between two closes of all lots in one calculation, the second close takes only what P still shows, the entry's size. So a part of the old lot stays with the new one. With several lots held the second close does nothing, and all of the old lots go (both recorded).

Under FIFO: for ordinary sizes, `strategy.close` beside a market entry of the same id uses only the lots open at the call.
`strategy.close_all` also uses only open lots.
While flat, neither close trades.
One calculation later the new lot counts if the entry has filled.
Only the earlier lots count when the close precedes the entry; the close is not sized at the fill. Under ANY a lot that opens before the call has ended is closed, too.
A named close called while flat does not wait for a later fill of a pending limit or stop.

Under FIFO, a close naming the entry of a lone negative lot, an explicit close for its full size and `strategy.close_all` each buy the offsetting quantity (rule 16).
Only the first close buys, in either call order, whether the calls come in one calculation or on successive bars.
With orders on the close enabled, the buy fills at the close; otherwise it fills at the next open.
A close naming a different entry does nothing.

Under ANY, the close is a market exit for each lot, with the lot's units and their sign (rule 16).
With a lone negative lot P is on the other side. No exit on it gets units (rule 10), so the close places nothing.
Even one calculation later, none of the closes fill.

The close rule decides the outcome.
The id keeps no memory of earlier orders.
When the script submits a wrapped entry while flat, no close in that calculation joins the entry's fill.

**8. Cancels.** `strategy.cancel(id)` removes the working order and every instruction of that id, also one still waiting for its entry, so no lot opened later gets its exit.
From each lot it takes one exit of that id, the first in the lot's list (rule 10), even one left by an ended instruction. A second cancel takes the next.
An entry's id does not reach the order that closes it.
Removing an order in a cancel group takes the other members with it.

Look at every lot's exits with the book as found, even if the cancel found nothing.
Then reset the book only if an order or a still active instruction went. So a cancel that takes a waiting plain order away also gives back the units that an earlier close of the same calculation has taken from the book.
`strategy.cancel_all` removes every working script order, exit call and exit. It always resets the book.
It takes a waiting margin call away at once and spends its number. A cancel by id never does. At the close the account looks again after the script's calculation. If money is still missing and no risk limit takes its place (rule 22), a new call with the next number goes behind the script's orders.
A drawdown, daily-loss or daily filled-order close survives a cancel of everything in the same calculation.
When one of these limits withdraws a margin call, no later call gets its number.

An order that a host sends beside the script was never played (rule 6). So when it is cancelled or replaced, or ends by itself, the book stays as the script's calls have left it, and no exit of the script gets a look. An order of the script that the host cancels goes as above.

## The exits

**9. What an exit covers.** An exit covers the matching lots now open and those opened while the instruction lasts.
With no entry name it covers every lot. With no matching lot it needs a matching working entry or plain order and waits for a lot of that name. An order that a host sends beside the script is none of these before it has traded. An order of the name that only closes doesn't end the wait: a lot that opens later under the name is covered.
Without either, the call is nothing: check no argument and refuse nothing. The same exit id and entry name keep their place among the calls.
Named and unnamed instructions of the same exit id can stand together.

Closing a whole lot ends instructions naming its entry. Exits on other lots stay.
A later call of the same exit id that names another group makes the exit's orders new, and their prices are that call's. Otherwise a price belongs to the call that made it, a limit's and a stop's with the call, a trail's with its start, and a later call with the same kind of price only moves it. A stop and a trail are one kind (rule 11). That holds while the exit's order stands: an exit that wakes, or that had no units to claim until now, gets a new order, and its prices belong to the call that is in force then (recorded). When a price that a call with `from_entry` has made has filled and no lot of that name is left, the call of the same id without `from_entry` ends too: it covers no later lot; its exits on other lots stay.
It doesn't matter which order closed the last lot of the name. Without a fill of that price the unnamed call goes on while a lot is open.

An exit id that takes units is spent on that lot. It gets no new claim, even after a cancel.
An order already standing can still trade before the next look.
An entry or a plain order that takes units from a lot leaves its id there in the same way: an exit of that id goes from that lot, and a later call of it finds the lot served. Its exits on lots that the order hasn't touched stay, and a call that waits lives on (recorded).
An exit whose prices all evaluate to `na` at run time reserves units but neither trades nor holds a group.
When only some prices are `na`, the other legs work.

Walk the lots in name order, oldest first within an id.
For each UTF-16 unit of the name update `h = 31 × h + unit` over 32 bits, starting at zero. A letter up to U+FFFF is one unit, a higher one, such as an emoji, is two.
Use `(h xor (h >> 16))` modulo the table size. Lowest place first. A new id goes to the front of a list.

Start with 16 places. Each time a fill looks up an entry id, even one already placed, it first doubles the table if the ids already placed number more than three quarters of the places.
A fill looks up its entry id when it opens a lot and when it closes a lot whole, even if another lot of that id remains.
Both paths use the same comparison: with n ids placed at P places, double when n > 3P/4.
A strategy.exit that names an entry id looks it up when the call is accepted, even if its order waits for a fill. A strategy.close looks up its id at the call when that id has an open lot.
A partial cut, waiting order, cancellation, close-all call or passing bar does not.
A call that takes several lots takes them in the table's order as it stands when the call is issued (recorded): one exit for five lots of five names keeps each order's place while its price stays, a call with another price puts all of them in the table's order, and a lot that opens later stands behind them (rule 11a); the growth its own whole closes cause changes only later look-ups.
An id enters with its first lot, or earlier with the first accepted strategy.exit that names it. No id leaves during the run.
A lot that an exit or a close opens has that order's own id, and that id counts. A margin call's is `Margin call <n>` (rule 21). A limit's close (rule 22) has its text as id: `Close Position (Max intraday Loss)`, `Close Position (Max Drawdown)`, `Close Position (Max number of filled orders in one day)` or `Close Position (Max consecutive loss days)`. A lot that it opens takes its turn at the place of that text.

Eight names at one place double the table at once below 64 places. At 64 or more, make that place a search tree.
Keep its root first. A new name follows its parent. Do not walk the names in sorted order.
On doubling, a split half with one to six registered ids becomes a list in its existing order.
Rebuild larger halves as trees. An unsplit tree keeps its root.
Replay look-ups to restore the order. Distinct names alone can miss a doubling.

**10. Units of an exit, and the look at a lot's exits.** A new lot gets one exit per covering call, named calls first. In each of the two groups a market exit (a close under ANY, or a margin call's exit) comes before the priced exits; otherwise call order.
Two places may have the same exit id. On an open lot, change the first matching exit or add one at the end; a later market exit goes before the lot's first priced exit.
At each look remove spent ids before dividing the lot.

A plan asks for the whole lot, a share or a quantity. A quantity applies separately to each lot. The whole lot is what opened it, sign and all, also when an order of more units below zero has turned it since: a lot that -140 units opened stands at 20, an exit for the whole of it sells -140, and it stands at 160 (recorded).
Count a share from the lot's original units, sign and all, and cut it towards zero to whole steps: half of -21 units is -10. The percent counts as the number that the script holds, exactly: 33.3 percent of 1 unit at a step of 0.0001 is 0.3329, because the double for 33.3 lies a little below 33.3. A share that comes to nothing is one step, above zero for such a lot too (recorded).
For an exit, take the magnitude of `qty` before comparing it with a step.
Below a step, a given quantity counts as missing. Use the share if given, otherwise the whole lot. When no quantity counts, a share of 0 or less, or above 100, stops the script with `RE10025`; beside one that counts it isn't looked at.
Each claim is the smaller of the plan, with its sign, and what earlier plans leave. A lot that lies below zero goes whole at its first claim, whatever the plan: a lot of -2 also when the exit asks for half of it or for one unit, and a second exit finds nothing left. The first exit keeps such a lot even while its price is far away, and the second never trades, even when the price has passed its level already.

Every covering call brings a look, even a repeat. A call whose id is spent on a lot does not cover that lot. Keep a changed request even when it gets no more units now.
A cancel by id, a better trail price or a fill taking units from the lot also brings a look.
Skip the look for the lot's own exit fill if it is still that exit's working order, made with units.
What its group took since collection does not change this test.

In list order, remake the called exit and any exit that:

- is asleep;
- stands beside its record, because it got units again after its group had taken them all (rule 11c); an order for which it claims and gets just what is on record stays as it is;
- was made with units different from its claim; or
- has a trail that just lost or regained its claim.

Decide that before applying the book's limit. An exit that was made with fewer units than it claims gets all its units again, also when its group had lowered it and it would get the same number: an exit asks for ten units and gets the two that the script's own orders leave it, its group lowers it to one while two sales cut the lot to five, and it closes two (recorded).
Grant the claim up to P on the lot's side. Grant nothing if P is flat or on the other side.
An exit that falls asleep loses its orders and leaves its group. On waking it gets a new place if it gets units.

A later exit can take only what the earlier claim leaves, even when the earlier exit has no working price.
When the first claim covers the lot, the second exit takes nothing.
When the first exit is reissued, the second takes only the unclaimed part.

**11. An exit's two orders, and its record.** An exit has up to two orders, a limit and a stop.
The stop stands at the nearer of the fixed stop and the trail's stop. When one order fills, the other goes.
Each has its own units, queue place and record. Its first price with units gives it the entry name then in use, or none. That name tells which call made the price (rule 9). A sleep doesn't take that name away: a close under ANY, whose own play cuts its lot, trades under it. Any other exit gets a new order when it wakes (a).

- a. After sleep or a change of group, make a fresh order at the back with the current name or none. Otherwise, when c calls for replacement, compare the new price and units with those still standing. A change sends the order to the back but keeps the original name. With neither change, keep its place and take the new comment. Making it without a price or units removes the name. A group cut alone does not.
- b. Each exit place remembers the last call's prices, comment, alert text and grant. The alert text is the one that this leg would carry: `alert_profit` for a limit, `alert_loss` for a fixed stop and `alert_trailing` for a trail if it is given, otherwise `alert_message`. A text that belongs to another leg changes nothing, nor does `disable_alert`. On a direct call for the same exit, entry and group, hold each order for itself against the last call. If all four terms match, keep that order in place with the units its group left it, also at zero (recorded), unless a look has made it anew since or has found nothing left for the exit (recorded). Take the new request and review the lot as usual. What is on record stays as it was, so an order that stands beside it is made anew by the next look, with all the units it claims (recorded). What a better price of the exit's own trail asks for is noted as the last call: the script's call in the same words then changes nothing (recorded). The better price itself skips this first test, like any look (recorded). Where it finds nothing left for the exit and moves none of its orders, it changes nothing: the record and the last call stay, and so do the units of its orders (recorded).
- c. In all other cases compare each price, comment, alert text and grant with the order's record. A match leaves the order alone, even at zero units. So a look doesn't touch an order that says what is on record, above and below zero alike: it stays as it stands, with the units its group has left it. The one exception is an exit that claims more units than the look can give it: its order is made anew, also for the number on record (recorded). An order that says something new is made anew, and with units: apply a and update the record. When the group took all the exit's units and it has units again, by a call, a look or a better price, the exit stands beside its old record. The next look at the lot, whoever brings it, asks it again, applies b and c and then puts the new terms on record.
- d. The stop's record uses its level. Start and offset matter only through that level. A stop that its trail has moved is on record where it stands now. When the group had taken all the exit's units its older level stays on record instead, so the next look makes the stop anew with all the units it claims, while the script's call in the same words leaves it as its group has left it (b; recorded). The look gives it less if less is held by then, and nothing if nothing is held (recorded). Sleep or a grant of nothing leaves no record, but for such a better price (b). An unstarted trail has no stop price on record.
- e. A group cut to zero is not reversed by the lot's own cut while processing that very fill. If the look behind that fill asks the exit and finds nothing left, it ends the memory of the last call like any other look (b; recorded).

For example, a group takes all units of an exit of 14, a call for 26 brings it back, and the group lowers that order to 21. The same call again keeps the 21, ahead of a rival.
A neighbour's call brings a look instead, and the exit has 26 again, behind the rival.
If the group takes all 26, the same call leaves the exit at zero, and a call for 24 gives it 24, behind the rival.
Changing the comment alone restores units, and the fill carries the new text. Changing the alert text alone restores them too, but no fill shows it.
The same request with a smaller grant can replace the order.
A larger request with the same grant can take more later.
If the group has emptied an exit and a call brings it back as a trail that waits for its start, the old stop is off the record, because such a trail has no price. A call back to that stop makes the order anew (recorded).

When every price on a repeat call evaluates to `na`, the exit has no level.
Remove its old bracket and keep its claim.
On either side, crossing the old bracket causes no fill.
If the claim covers the lot, the second exit also takes nothing and the lot stays open.

**12. Trails.**

- a. `profit`, `loss` and `trail_points` count from the price at which the exit's own lot was booked, also in a call without `from_entry` that takes several lots, under FIFO and ANY, with orders on the close and with calculation after fills (recorded). When a call gives a price and a distance for the same thing, the one the price reaches first counts. An infinite distance gives no level (rule 13). For a start add `trail_points × tick` to the entry for a long, or subtract it for a short. A stop, a limit and a trail's start are counted alike: divide the price by the tick and cut toward zero, then go one tick farther from zero if a rising price reaches the level. A level within the allowance of a tick (rule 1) stands on that tick. Compare whole ticks to test reach. Keep the level as a count, even when the trade export and Pine give different last bits for its price.
- b. A trail whose chosen start counts to zero ticks runs from the call with zero as its best price so far. It takes the current tick if that is better. For a short, starts of 0, 0.4, 0.6 and −0.4 tick all count to zero. A huge start whose product with the price steps wraps to zero does not. Without `zero_start_is_none` a start of zero is a start like any other. A nearer start from `trail_points` takes precedence over an unused zero price. Otherwise a trail starts when it looks at a price at its start or beyond; before that it has no stop. Keep the best price seen. Cut a script's `trail_offset` toward zero to whole ticks before the machine gets it. For a long, subtract `offset × tick` from the raw best price. For a short, add it. Use double arithmetic, then count the result like any stop (12a). The nearer of the fixed stop and the trail's stop counts, the two compared as the bare numbers they are, before they are brought to a tick. When they are equal, the fixed one counts. At one tick this decides only the comment of the trade. One comment goes the other way: beside a short's trail that runs from the call, a fixed stop that the price has passed already at the call names the trade if the next price still reaches it, else the trail does (recorded). A price at the stop meets it, also the one that has just made the best: a trail without a distance trades where it starts. Without `trail_meets_at_best` a trail whose stop counts to the tick of its best price rides it: a price there leaves it alone, and the first one beyond trades it, on the way at the best price, behind a gap at the opening's price. At a start pause all trails see the tick, also when the pause is at the open, an extreme or the close. The next look there, after the second round, sees the raw chart price. At ordinary prints use the raw chart price. Compare it with the start tick times the tick size, including the last bit. At its call a trail starts if the price here is at its start or beyond, and the tick here is its first best price. Without `trail_counts_call` it begins with the first price after its call. While the pause at its start is still to come (rule 2) the tick decides that too, even where the chart's own price lies a part of a tick short of the start. Once that pause is used, the chart's own price decides, also for an exit that has its order.
- c. In a calculation every exit made anew looks at once. A trail that this calculation has started keeps its first best price until the calculation ends, whoever's call makes its exit anew. One that was running before sees the chart's own price at such a look. During a fill round a remade exit waits for the next joint look. At the open, either extreme or the close, a trail remade during the joint look may still look in that pass (rule 2c). At a start pause between those prices, skip a trail if it had already started and was remade in that pass (rule 2b). A trail that gets its claim back looks at once at the restoring fill's booked price, or here without a fill. The trail of an exit born with its lot first sees the price the lot was booked at: behind a stop or a market order the one with the slippage, behind a limit that needs extra ticks the booked one too, not the one the way had to reach. It does not look again in that round. A trail that is an order of its own and has waited for that fill sees the price that *The first turn of an order at a price* names.
- d. An extreme is a print even at the opening price. Skip the trails' look just after a start pause if the raw extreme goes no farther than that start, measured the way the price moves. The way has to have paused there: where the trail with that start has just gone with an order at the same tick, there was no pause, and all trails look (recorded). The account always looks. An improvement of even the last bit over a best kept as ticks times tick size counts at a print, not at the exit's own call. A stop that moves to another tick takes a new place, and an unchanged one keeps its own. The exported price does not decide whether the best price improved.
- e. Look in the order the trails began. A change of start or a restored claim puts a trail last. A better price works like the exit called again and brings a look at the lot's exits. The stop that it moves says something new, so it gets the units back that the group has taken, above and below zero alike. An order that says what is on record stays as it stands (rule 11). What a better price asks for is noted as the last call, but it isn't held against that call itself (rule 11b). So when the group has emptied an exit, a call or a better price has brought it back and the group has then cut it, the next better price gives it all its units again, also where the stop stays on its tick (recorded).
- f. Forget the start and best on a change of start, cancellation or loss of the claim. A change of offset or size does not erase them. Trails still look while asleep or without units.
- g. A trail that is an order of its own stands for all the lots it closes. It has one start, one best price and one sum of units, and it trades as one. If the price at which it starts meets its stop as well, it trades there in its own turn (rule 13). Where calls wait and `looks_after_each_lot` is on, the way of a made bar pauses at its start as at that of an exit (rule 2): the trail starts behind the orders there, all running trails see the tick of that start, the account looks, and a stop at that very price trades in the second round, beside what the way has run past unseen. With `trail_meets_at_best` its best price is the price itself, also between two ticks, and only its stop goes to a tick; it looks at the opening of a made bar, and at a chart's own close, behind the orders there, like the trail of an exit (rule 2c). There it also starts if that price has jumped over its start, and a stop that this has moved to the price itself trades in the second round, if there is one. At a single trade it looks behind the orders, too, and such a stop trades there behind the account's look, where the live leg ends (rule 1). On the way to that trade it starts where the way comes to its start. A stop that lies there as well is met, and fills at the trade with the other stops, as that of an exit does. Where calls wait and `looks_after_each_lot` is on, the account looks at such a start on the way, too, and its order has its turn at the trade; a start at the trade itself is a pause as on a made bar. Its stop is an order that comes into being where the trail starts, and takes a new place behind each look that has moved it to another tick, as that of an exit does (d); of several that one look has moved that of the trail that began first goes first (e). It begins when it has both its call and a lot, and anew when a replacement changes its start. Without the word the stop has the place of the trail's call. A trail whose first lot opens at that very price starts with it. While none of its lots is held no price counts, neither for its start nor for its best price. With `trail_meets_at_best` that includes the price of an opening, of a single trade or of a chart's own close at which the last of them goes: the lot has gone in the round before the look, however long it was held (derived). Without the word the trail looks ahead of the orders, so that price counts. On the way it counts in both cases, because a lot is held up to the price at which it goes. What has started stays started, and a lot that comes under it later takes it as it stands. The price at which that lot opens counts where a stretch of the way begins there, and in a run fed by prints the print at which it opens. A replacement that keeps the trigger state goes on from the best price of the order it replaces, and a pause that this one has yet to make is still to come.

With the magnifier on, the last jump in rule 1 applies to trails too.
A stop passed on the jump fills at the chart close. A start passed on the jump can leave a zero-offset exit until the next session.

Reissuing a trail on every bar keeps its peak when only the offset changes.
Changing the start resets the peak.
At equal distances from the open to the high and low, the low still comes first. The start and peak rules apply with and without smaller bars.
At the end of the range a next-open order has no next open, so the report marks the trade without a sale.
With orders on the close, that order closes the position before the run ends.

## The fills

**13. A round of fills.** Of the orders this price has reached, the batch sent first has the turn, and its orders fill as below. When it has traded, whoever listens hears of it and can send, move or cancel orders. Then ask again whose turn it is. An order names its batch (`Request::batch`): all orders of a script are one. An order that names none is a batch of its own: a child counts from its own call, a replaced order from the replace. A host's own order beside a script's stands between them by the time at which each was sent; one that is replaced, by the time of the replace. One that can't trade at this price stands between none: what the script has sent before it and behind it is one batch. A close at a price has no side before its turn; for this question it counts as a close of what is held now. Market orders that come with ranks go by them among themselves. Behind the closing calculation only the orders trade that have a round there (rule 3a).
A waiting margin call joins the same round as a market order on its side. Beside a script it is one of the script's orders, sent when it is made: a host's order that was sent before goes ahead of it, a later one behind. Elsewhere it goes behind all orders that wait when it is made. If the newest of them names its batch, the call is one of that batch, also if that order is cancelled or replaced afterwards. Collect all market orders and reached stops of the batch with the units they have now.
Market orders come before stops. Among stops take the harder level first, then queue order.
The buys fill, one after the other, then the sells. An order of units below zero (rule 4) stands with its call's side, not with the side that the sign of its units has: a purchase of -2 units fills among the buys, in its place in the queue.
A market buy or a reached buy stop fills before a waiting margin sale at that point.
When a side runs out, collect what was made meanwhile. Add it at the end and take buys first again.
When none remain, fill one reached limit with its current units, buys first, then the harder level, then the queue.
Start again. On historical bars each working price ends a leg, so this priority never puts a later crossing ahead of an earlier one.
On a live leg the chart sees only the end, so orders take their turns there in this priority: of several limits that one step passes, the harder one fills first, whichever was called first (recorded). On a step from 102 to 107 an order to sell at 105 goes before an exit at 104; on a historical bar the exit goes first. The price paid still comes from the path. A market order sent by a calculation of a live bar trades at the end of the next update's first leg: at the new high or low that the bar has made since, with both at the one farther from the price it was sent at, with neither at the update's own price. An end of the bar that is only its opening is not new, for the orders have seen it there. The way doesn't go back to it, as on TradingView: a limit that lies between the opening and the new end isn't filled by a way back. A market order from a bar's last calculation trades at the next bar's open. At the end of each live leg, and at the trade that opens the bar, a stop that this price has just moved to itself has its turn too. So a trail without a distance trades at the price that starts it, or at the next one if it runs from its call (rule 12b). A margin call found there trades behind the calculation at that price or, without one, at the next price at which the orders are matched.
A stop-limit arms at the leg's end: on a move from 100 to 105 a buy stop at 102 starts a bid at 103 that waits until the price comes back to 103.
Check a new lot's exit at the leg's end too: on a move from 100 to 95 a resting bid pays 98, but its new offer at 97 must wait because the price is already 95.

A script that calculates only at the close also has its live orders matched at each state of the chart. The account looks only there as well, at the end of each leg behind the orders, and sees no trade between two states (recorded). There is one more look, by the machine's own choice: where the way from one state to the next comes to the start of a trail for the first time, the account looks there as on the way of a bar. What waits or is sent there trades at the next state, or at once if a state stands at the start (derived). The end of a bar is such a state too, also of a bar of one trade: a margin call that waits trades there at the closing price, before the closing calculation (recorded). In a native run on trades every trade is a state, and the end of a bar is one for the account's order alone: no other order has a turn there.

At collection a stop-limit whose stop is reached becomes a limit at the back, of several the one with the harder stop first, then by the queue. So of several that one price sets off and fills the harder limit goes first, at one limit the harder stop, then the queue (recorded).
Its group does not notice. It can trade at this point or remain a limit on later bars.
A collected order keeps its units even if its lot disappears. Only its group can take it away, or a host that cancels it or calls it anew in the notice of a fill (rule 6).
That holds among the orders of one batch. When a host hears of a fill and trades an order of its own at once, before the rest of this batch has had its turn, collect that rest anew (rule 6).
An exit whose limit and stop are both reached trades as a stop.

Book market orders and stops at the point's price with adverse slippage in whole ticks.
For fills without a gap, Pine reads `count × tick` and the export shows `count / pricescale` (rules 1 and 13).
A host can change slippage during a run, and each fill uses the value in force at that fill; turning off `calc_on_order_fills` stops calculations after fills, and turning it on resumes them only if the run began with it on.
The run keeps the `process_orders_on_close` and the `close_entries_rule` it began with.
Limits have no slippage. Without `limit_without_slippage` a limit slips like a stop, but none is booked beyond its level, unless it has `fill_through`.
A limit needs n ticks beyond its level, where n is `backtest_fill_limits_assumption`, or `limit_fill_penetration_ticks` in a native run.
It needs them in every round. Without `limit_distance_at_opening` an opening that has reached the level trades the limit at that price, but one that is sent at the opening itself needs them there. Without `limit_distance_with_smaller_bars` a touch is enough in a run with smaller bars or a made path. Without `limit_distance_behind_stop` a stop-limit trades at a touch once its stop is met.
An order may carry its own n. A limit with `fill_through` or `ignore_penetration` trades at a touch.
Compare the extreme with a finite trigger in whole ticks before choosing the booking price (rule 12a).
A touch that is not enough leaves no trace.
Exactly at the trigger, book the limit's own price. Farther past it, book the price here. Without `limit_level_at_start` a stretch of the way that begins exactly at the trigger books the price here too, and so does a stop-limit whose stop is met there.
What a fill brings goes on from the price at which its order trades, also when the way had to come farther: for such a limit without `way_on_from_distance`, and in a native run with the nearest tick for a level short of the middle between two ticks. That is its children, what the program sends when it hears of the fill, and a close that gets its first lot there. All orders that are due at one place with one price trade first. Every other order goes on from that place, up to which it has had its turn.
This choice affects the booked price only. The required distance still applies at the open.
At an open until its calculation, at a chart close to which the price jumps from another last smaller close (rule 1), and at the close after the closing calculation, always use the price here.
When the limit was made plays no part.

At the open, apply rule 12a to a fractional request, then require the declared n ticks beyond the limit.
For example, with one tick required, a fractional open at the low can fall short of the trigger.
When the low later reaches the required tick, the order fills.
With three ticks required, neither buys nor sells fill after only one or two ticks; both fill after three.

A stop placed just after an entry follows the same rules. A gap through it fills at the open. A touch on the way fills at its level.
An earlier exit can reserve all the units until its claim is released (rules 10 and 11).
After a limit fills between pauses, the calculation waits for the next extreme.
If the new stop is already passed, it can fill there in the second round (rules 2 and 3).

An infinite distance, also a finite one whose distance × tick is infinite, gives no level, whatever its sign. A price for the same thing then counts alone.
Without one a profit is taken at once: the whole exit is a market order. A loss and a trail's start are never reached.
What a trail was given can count to zero ticks: a start of zero, a huge one that wraps to it or to the tick below, and a `trail_points` without an end, also a finite one whose distance × tick is infinite. Then its own lot sees a price of zero, a long one as a drawdown of its whole value and a short one as a run-up, and the account sees nothing of it (recorded). A start of zero shows it where the trail starts, so already at the call. The other two show it behind the orders of the first price after the call: a lot that leaves there has not seen it, and one whose trail still waits for its huge start never does (recorded).
An infinite price in `strategy.exit` is counted like a huge one (*Prices on ticks*), so it can come back at the other end. With a `minmove` of 1 a limit or a stop above everything is reached at the next open and one below everything never, for longs and shorts alike, and a trail's start above everything starts the trail at once.
With a `minmove` of 25 and a scale of 100 the limit and the stop are the other way round. With a `minmove` of 10 and a scale of 1 all three depend on the side. On these two grids that is recorded for huge prices; for infinite ones it follows from them (derived).
In `strategy.entry` and `strategy.order` an infinite price counts as none given.
A stop already reached when placed fills at the next price, here the next open for both longs and shorts.
An explicit `na` supplies no level, so the machine places no order for that leg.
That leg leaves the lot open.

**14. Groups.** A group has a name and a kind, cancel or reduce.
The same name with the other kind is another group. Entries and plain orders can use either.
An exit's group always reduces. A market order joins the group that it names; a script's names none. An order that gives a group's name and no kind is in no group either, but the name counts where a later call of its id is held against it (rule 5; recorded).
Without `group_ends_other_side` one name is one group, whatever its members do, and a fill that reduces lowers all the others where they stand, on both sides.

The name finds the group while it has a member. An entry or plain order joins with its call.
An exit joins when it has both a working price and units. An unstarted trail alone holds no group. A trail that is an order of its own is a member from its call on.
A member leaves on fill, refusal, cancellation, replacement or the end of its lot.
An exit also leaves on sleep, loss of its units or removal as spent. A close at a price that is an order of its own leaves when it falls asleep, too, and joins again when it wakes (rule 22).
A collected entry or plain order cut to zero stays until its turn.

A fill acts on its own group. If that group has emptied, the fill acts on nobody. Members with the same sub-group number leave each other alone. A script's orders have no such number.
A late fill can free the name even when a newer group has it. The newer group lives on with its members.

A member that fills acts on its group as follows:

- Cancel: every other member goes with the fill that ends the order. A fill that leaves it working ends nobody.
- Reduce: subtract the units actually filled, with their sign, from each price on the same side, down to zero. A fill of -2 adds 2 units to each that isn't at nothing; a price of an exit that stands at nothing stays there, also while the exit works at its other price (recorded). Take the other side to zero. A zeroed entry or plain order goes. A zeroed exit stays on its lot and leaves the group. Its claim and original entry names survive. A share that was fixed at its call is a size like any other: the units come off that size, also when less is held by then.
- Already collected: cancellation or an opposite-side reduction prevents the fill. A same-side reduction leaves the collected units intact.
- Members keeping units go to the back in the order of reduction. The reference platform's runs of one script differ on that order.
- A reduced stop-limit waits for its stop again. It can reach it again at once.
- An entry and its exit in one reducing group: the exit of the lot that the entry's fill opens isn't lowered by that fill. It is born with all its units, called before or not. An exit of the group on an older lot of the entry's side goes to zero with that fill, as the whole other side does. An entry that still waits follows the same rule at an exit's fill: on the exit's side it loses the units, on the other side it goes.

A cancel group also goes with a member that is cancelled by its id (rule 8), called again without units (rule 5a), replaced (rule 5d), or refused at its fill by its own highest price (rule 20). What a native program cancels or replaces goes alone, without its group, and only with `money_at_call` does a member have a highest price.

For example, an exit that still waits does not yet belong to the group when another exit fills.
The reversing entry includes what the book still holds.
In a breakout pair the opposite entry, sized while flat, can fill later on the same bar after the first exit.

**15. What a fill closes.** An exit closes its own lot first.
Under ANY a close takes the lot it belongs to first (rules 7 and 15). The displayed id does not select it.
A FIFO close takes lots of its id first. Then take the oldest lots.
Remove emptied lots and their exits before reviewing the exits of a partly cut lot.
Closing a whole lot ends the instructions naming its entry (rule 9).
When no lot is left, also on the way through a turn, instructions covering lots end. While lots remain they stay, even if the units add up to zero. Waiting ones stay.
FIFO reports the oldest lots closed first. Its list goes through its own lots by the sums of rule 16. What is left over there opens a lot in the list. Once an order of units below zero has filled, that can happen even when the order has found all its units in the orders' lots. The money of rules 17 to 19 goes by the list. ANY lists the lots actually closed, in fill order.

For `strategy.exit`, take the first nonempty text from the filled leg's comment, the common comment and the exit id.
Use `comment_profit` for a limit, `comment_loss` for a stop and `comment_trailing` for a trail.
The leg decides, whatever the gain or loss. Omitted text, `na` and `""` fall through alike.
The fill, the trade and `strategy.closedtrades.exit_comment()` all show the same text.

**16. What a fill opens.** An order goes through the lots of the other side in their usual order (rule 15) and takes from each the smaller of what it has left and the lot, both with their sign, until it has nothing left. What it has left is counted in 64 bits like a size in the call: behind a lot far below zero it can come back at the other end (recorded). What is left opens a lot on the order's own side, with its sign and the id of the order that fills, also for an exit or a close.
`strategy.exit` makes its order with the units it claims (rule 10), sign and all. `strategy.close` under FIFO asks for the units of the id as the position sees them and does nothing when that isn't above zero; under ANY each lot of the id gets an order of its own.
For example, with lots of 12 and -2 an exit on the second lot sells -2. That ends its own lot, and the position goes from 10 to 12. Under FIFO the list of trades books the sale on the first lot: there it holds 14, and the second one stays open with -2 (rule 15).
The book is set to the open lots. Give the new lot its exits one by one.
Take the calls naming its entry first, then the others. In both groups take closes first.
What is due at this price joins the round at once.
Under ANY, a margin call still covering the position gives the new lot its own market exit.
It joins the original sale in the same round and follows rule 13.

An exit stop reached as the lot opens joins the entry's round.
At a separate chart open the stop takes that open with adverse slippage, even when the first smaller open differs.
A standing exit applies to a later addition too.
Each lot's target and stop distances count from its own entry.

Keep the signed size q of each lot, on the side of the order that opened it.
The position is `Σq`. For a nonzero position use the entry average from rule 17.
At a zero sum the average is `na` and the open result zero, even if lots are still open.

With a negative sum an exit gets no units (rule 10), so neither leg fills even when both levels are reached.
At full margin, the account sizes buys as for a short.

**A reversal has no rule of its own.** An entry against the held side adds the opposite units in the book to its request.
It trades as one signed transaction. It closes the held lots and opens the rest as a new lot under its own id.
The old side's exits end with their lots. No step asks whether an order is a reversal.

Rules 4, 13, 15 and 16 cover the reversal.

## Money

**17. Equity.** Equity is the initial capital plus closed results and the open result at the price here, less commissions paid.
What closed trades have won and what they have lost are two sums, one trade added after the other. The net profit is their difference; one signed sum can miss the last digit.
Under FIFO the account closes lots in the order shown by the list of trades.
Pine uses `count × tick` for gross profit and loss.
A percentage fee counts from the booked price, the same `count × tick`. A fee per contract uses the units. Both keep the sign of the units: an order of units below zero (rule 16) gets its fee back.
For an order of W units with fee F, each lot it closes or opens takes `r((units / W) × F)` independently.
When part of the new lot closes, it pays `r((part / opened units) × share)` using the lot's rounded opening share.
With `account_fx_at_bar_open`, which a script's run has on, a chart bar has one conversion rate, the one in force at its open, whichever smaller bar a fill or a look falls in. Without it each price takes the rate in force at its own moment. A fee is converted once, at the rate of the bar or the moment in which it is paid.

What the open lots have paid at their entries stands among the losses, as one running sum X. An opening adds its fee, and each trade takes its own share out again as its result is booked.
X is never added up anew from the lots. A last digit, or what the rounded shares leave over, stays in it, even when nothing is held.
With W for what the trades have won and L for what they have lost, each trade after its own fees, equity is `(capital + (W − (L + X))) + open value`, added in this order.

At a margin check, use the following calculation for longs and shorts. Let q be the quantity still held in each lot and p its entry price.
Use the held size from rule 18, `N × 1e-8` units for the steps held, each result on the way as a double; a short's size is the same, its side kept.
Start the sum at zero and add each `q × p` in fill order. Multiply and add separately in double arithmetic.
For a nonzero total quantity Q, divide once: `average = sum / Q`.
At price x the open value is `(x − average) × signed Q`. The signed quantity is positive for a long and negative for a short.
At a tie, use the position average to decide the first margin order. Summing separate lot profits can miss a margin order at a tie.
See rule 19 for the funds check and rule 22 for risk limits.

Write `r(x)` for rounding to ten significant digits, half up, never coarser than a whole unit of money. The digits are those of x's shortest decimal, not of the double's exact value.
That is `ten_digit_money`, which a script's run has on. A run without it rounds no money; its net profit is one sum of all trades, a size is the double next to its decimal, and a single lot's average is its own price.
A side's rate is point value times its margin fraction.

**18. Sizing from money.** For a default size, use the price a straight move to the order would give.
A calculation after a fill supplies the price and equity for new calls. It does not resize an existing order.
For a market order use the price here. For a stop use the farther of here and its level.
Include adverse slippage in both. For a limit use the better of here and its level without slippage.
For a stop-limit take the farther of here and its stop, then the better of that and its limit, without slippage.
The level is the tick on which the order's own stop or limit stands (rule 12a).
Form the price first: `(tick count × tick) × point value × conversion rate`, multiplied in this order, gives the unit cost before fees.
Include signed slippage in the tick count where due.
At a price of exactly 0 a default size from money is a size of nothing, with a fee per contract too (recorded): an entry against the held side closes it and opens nothing, any other entry or plain order isn't placed (rule 5a). At a price below 0 the sum is the same as at any other. Mostly the size comes out below zero, and that stops the script. A size given in the call fills at such prices.

Use the specified cash as it is written, with all of its digits, or the percentage of equity at the call.
Cap the default percentage at 100% before fees only when both margins are zero.
This does not cap an explicit size, the resulting holding on an addition or the whole transaction on a turn.
With both margins positive, use the requested percentage. Do not cap it at the reciprocal of the margin fraction. Rules 19 and 20 decide whether it fits.

With one margin zero and the other positive, use the requested percentage on both sides.
Rule 19 explains when an entry opens nothing or a turn only closes the old position.
No additional refusal at the fill is needed.

Only a size based on a percentage of equity keeps back commission, according to the declared fee type. The reserve for a fee in percent is part of the declared size and is read once, at the start; a fee in cash counts with its value at the call.
The money is `r(equity × (percent / 100))`, the percent divided by 100 first. A fee per order, the declared amount and not rounded first, is then taken off it, and nothing is rounded again. If it takes exactly all of the money, the size is one of nothing. If it takes more, the money is below zero, whatever the margins: at a price above 0 the size is, too; at a price below 0 it is above zero and trades (recorded). Add a fee per contract to the price. At −1 with a fee of 3 a unit costs 2, and the call gets its size as at any other price (recorded).
For a positive percentage fee use `price × (1 + fee)` to ten significant digits.
For a zero fee keep the unrounded tick product. Omitting commission gives the zero-fee quote.

For a default size, divide the money by the unit cost in double arithmetic.
Cut the quotient by its decimal digits, towards zero. A size exactly on a step stays there. It counts only once it is cut (recorded): below zero it stops the script with `RE10024`, and so does one that is no number, where price and fee per contract come to exactly 0. Cut to nothing it is a size of nothing, on either side of zero.
With an equity below zero a share of it is no units. Only with both margins zero does Pine stop the script with `RE10141`, as soon as the share of a negative equity makes a whole step. An equity of exactly 0 goes through the sum like any other: without a fee per order nothing is left of it, with one the money is below zero, and the script stops with `RE10024` (recorded).
For a size given in the call, cut the supplied decimal down to whole steps, never to the nearest.
The step is the case's own `syminfo.mincontract`. A quantity in one call replaces only that order's default.
It does not change the minimum. A missing field does not establish a step of one.
Without a declared step, cut an entry or plain order down to its first six significant digits, using a step no smaller than `1e-8` and no larger than one whole unit. A zero count places no order. A declared native grid checks an explicit size for admission instead of resizing it. When testing a fractional symbol, supply its actual minimum.

For k whole steps, the size in units is `N × 1e-8`, N the whole number nearest to `(k × step) / 1e-8`, a half going up; a short's size the same, its side kept.
Each result on the way is a double, which can move the last digits of a very large size. From `2^51` such units up, that is from 22517998.13685248, nothing is rounded any more, so a half stays.
The same rule holds for every step. The size of a position comes from the steps of all its lots together, as one product.
A script reads this very number as `strategy.position_size`, and what follows from it: its average price and its open profit (recorded), and the most units held, whose last bit is derived. Above 22,517,998 units the last bit is derived for all three. The size of a single trade, `strategy.opentrades.size` and `strategy.closedtrades.size`, is the same double, from the steps of that lot alone (recorded, up to `10^18` steps), and so is the answer of `strategy.default_entry_qty` (recorded). The rows of the report write the whole steps as a decimal. The book keeps no more than that of a closed trade, so where an earlier close has taken a part of a lot with more than `2^52` steps, the last digit of the rest can be another one.
A size that is a whole number of the book's unit trades exactly as it was named, at every size that the book takes.
Keep the same size through the fill. At the sizing price, `strategy.default_entry_qty` quotes the new units alone, even on a turn.
It answers for any price, also one below zero. It counts the price in ticks like a price of the chart (*Prices on ticks*) and divides the money by what one unit costs there. The sign of the size follows by itself. No size is too large for the question, and the script goes on: past the range of a double the answer is `na`, and where the count of steps comes back as 0 it is 0 (recorded). The count of the price in its price steps has 64 bits, too, but it stops at their end: with steps of 0.01 every price from 92233720368547758.07 on counts as that one (recorded). With both margins zero a share of an equity below zero stops the script here as well, unless the size comes out above zero: at -5 with a fee per contract of 3 a unit costs -2, and the answer is the share divided by -2 (recorded).

**More than the book can count.** The book counts units of `1e-8` in a whole number of 64 bits with a sign, which has room for 92233720368 units. A close, a stop or a target that names more than the book can count closes what is held and is never refused for its size. An order that can open first makes the unit of the book larger, by ten as often as the order, what is held and what waits need it, as long as every count stays whole. Where no unit up to a whole one has room, or a count of the book is no whole number of the larger one, the call is refused. A native program reads `InvalidQuantity` there, or `OffGrid` if the size itself is no whole number of the larger unit. A script's order is gone, with the warning `order_size_not_counted`, and its run goes on. What the book can count at the call and no longer at the fill ends at the fill (`UnrepresentableQuantity`).
An order at market is counted at its call, beside what is held and what waits before it. One at a price has to fit alone at its call, and beside what is held when it trades.
This holds for a native program, with a declared step as well, and for a script without a declared step. A script with a declared step counts in that step.

For a stop sized as a percentage of equity, use the stop price with signed slippage and allow for commission.
Omitting either cost can change the size.
When a stop-limit sized as a percentage of equity can fill across a gap, it keeps the size of its call, set at the better of its stop and its limit without slippage.
A jump beyond its limit arms it; a return can fill it.
This applies to buys and sells.

**19. Funds at the call.** Mark equity E at the calculation's tick price, `count × tick` (rules 1 and 17). Use the current tick price for the cost tests. Do not reserve a new commission here.
Carry gains and losses at full precision. Printed equity can hide a difference of one bit.
Without `money_at_call` an order isn't asked here but at its fill, with its fee, at the price and the rate there. Only a size that is worked out at the call has to fit at its call as well.

For a market entry or plain order against a holding, use **one test at every equity**.
What stays open is asked at the dearer rate of the order's side and of the side that stays.
While the equity isn't above zero nothing is asked of an order whose own side has no margin; above zero, what it leaves is asked for at the rate of the side that stays.
So a buy of 2 against 6 short is refused if the account has less than the 4 that stay need. The border is zero itself, for a buy and a sell alike: at an equity of 0 nothing is asked, at 0.01 it is.
An order whose own side has a margin is refused below zero, also when it closes exactly everything.
So the call passes the margin check if either condition holds:

- **(i)** The ordinary test below admits it after any entry cut.
- **(ii)** Equity at the call is zero or negative and the order's own margin rate is zero. Place the full order without any money test, including the entry cut and the price test.

From flat, an entry with zero margin cost passes the funds check even at negative equity (rule 19). Except for that case and (ii), use the ordinary tests:

- For an entry, add its own units to the filled units on its side. Units below zero (rule 4) close nothing, so there it is all that would stay held, `abs(filled position + signed order units)`. The rate is that of the order's own side. If `r(units × price × rate) > E`, keep only enough to close the other side of the book. With nothing to close, rule 5a applies: the older order goes. What is needed keeps its sign and is compared like any other number, also at a price below zero.
- For either order, take `abs(filled position + signed order units)`. Use the higher of the order's rate and the rate of the side left holding units. On a full turn only the incoming rate counts. Refuse if the rounded cost of the remainder exceeds E: the older order stays (rule 5a). Equality fits.
- Test the quote of rule 18, before its conversion, against `r(r(money / rate) / units)`. Equality passes. In an account of another currency this amount is money of the account, and the quote is divided by `1 / conversion rate` to meet it, not multiplied by the rate (recorded). Where this comes out below zero there is no limit, and every price passes. For an opening part, test only the units beyond the opposite filled position. Use the order's rate and E less the margin of filled units on its side. A stop-limit whose stop is already reached can be tested at the calling close. A side without a margin has no limit.
- For a reduction, test the units left with E and the held side's rate. This is a separate price test. Use the price the order would get, including slippage for markets and stops. A limit has no slippage. When nothing remains the reduction passes this test without division. Units below zero (rule 4) get the price test of an order on the other side with as many units above zero.
- A side without a margin is shut while the other side has one, `minmove` is even and the equity is above zero. An order that would leave units open on a shut side is refused whole, whatever its price and size, an entry and a turn, too. So a plain order cannot cut the units held there, while a close still trades. An order of units below zero (rule 4) isn't refused there: it adds them to that side and has no limit. Too dear at the rate of its own side comes first there, too, so the call keeps no units and the older order goes (both recorded). Without `free_side_shut` it trades. Only the call asks this, never the fill. If the host supplies only a tick, its `minmove` counts as one. A market whose step grows with its price goes by the lowest step of its table, counted in that step's own last decimal place: 0.0001 counts as 1, 0.25 as 25 and 10 as 10. A count of 1 is recorded, the others are derived. Without a table the declared tick counts.

Below zero equity, (i) always fails at a price of zero or above. With zero own margin, partial, exact and larger orders can fill in both directions.
Reversals open the requested lot as well as closing the old side. Clipping the entry would lose that lot.

At zero equity either condition can admit the sale. A partial sale with a positive long rate and zero sell rate passes by (ii).
Reversing the rates makes the partial sale fail both tests. An exact sale and an entry cut to the closing part pass by (i) at positive rates.
Both leave nothing. Zero does not exceed zero.

The same test applies to buys at zero equity. A partial cover passes at zero buy margin and fails at positive buy margin.
The exact cover and the entry clipped to a full cover both pass.

Suppose H units are held long. One market sale of H + 1 turns the book short.
A second sale of one still reduces the filled long. Its price ceiling uses H − 1 at the long rate, after fees already paid.
The same ceiling goes to the open.

Closes and exits are never checked. Even below zero equity a named close can trade.
If a forced sale gets there first, the close can open a short.

Equity one double step below the rounded cost fails at the call, even if the next open is cheaper.
With the tick product equal to the written price, equal funding passes at the close or at an affordable next open.

For a market entry or plain order against a holding, the test applies in both directions.
An earlier entry or close of all lots in the same calculation does not change which test applies. After such a close an order up to the held size still counts as a reduction, so at its fill it can open even on a shut side.

**20. Funds at the fill.** Outside rule 19(ii), test the price of a market order and of a stop again wherever it fills, and that of a limit where it is booked at the price of the print and not at its own (rule 13): at an open, at a chart close to which the price jumps from another last smaller close, and behind the closing calculation. The open is recorded, the other two are derived.
Use the booked price, including slippage, with the money, rate and units from the call. As in rule 19, a highest price that comes out below zero is no limit, and every price passes.
So a market order that a calculation of a live bar has sent is tested at the price of the update that would fill it, and if the money doesn't cover it there, it is refused for good.
A limit that the price reaches on the way of the bar is not tested again.

An exact tie passes. A refusal fills nothing, and the order goes. An order that its own highest price refuses ends its cancel group with it; one that the account or a limit refuses does not.
The book keeps what the order played. The exits it put to sleep stay asleep.
If a turn fails, neither part fills. The old position stays whole.
Outside rule 19(ii), each plain order faces its own tests at the call and its own price test at an opening fill.

A market order that fails the price test at the next open or update leaves the old position intact.
From flat, a gap can likewise prevent a sized entry from opening.
When the opening price leaves enough money for only the smaller of two plain orders, only that order fills.
This holds in either call order, on the same side and on opposite sides.
When the opening budget covers both, both fill.

**21. The margin call.** The account looks at each pause, at the closing looks of rule 3a and after each lot a fill closes, cuts or opens. A new lot is looked at by the account first, then its exits are made. If that look finds that a limit is reached, they get no order. Without `looks_after_each_lot` the account looks once, behind the whole fill.
The look after a lot does not yet count that lot's new result and fee.
They count from the next look, even within the same fill.
Entry fees paid earlier stay paid.

The shortfall is the money missing in the first line below, so even negative equity can cover a negative requirement.
Do not round equity. Do not round the difference either. Let k be the price in ticks:

- `missing = r(held units × (k × tick) × point value × conversion rate × margin fraction) − equity`.
- `short = r(missing × 100 / margin percent)`. A margin declared as a fraction divides by the fraction, without the 100.
- A positive `missing` asks for `4 × floor(short / ((k × tick) × point value × conversion rate) / step)` steps, the price taken without its sign. Floor first, then multiply. The 4 is a script's `margin_call_multiple`; a native run gives its own number. If the floor is zero, ask for one whole unit, not one step, and for all that is held where a step is larger than one unit. Without `margin_call_whole_unit` the need isn't rounded, the multiple comes before the cut to whole steps, and what doesn't make a whole step asks for nothing. What is missing by no more than four last bits of the larger sum, need or equity, is no shortage then, and a call that ends that close below its next step sells that step too. Count either at most as what is held at that look. At a price of exactly 0 no call is found and none is numbered; the next look at another price counts anew. A call that waits already trades there with the count it had, like at any other price.

Multiply and divide in the order written (recorded). What is held at a look counts by the units that the money takes (rule 17), cut to whole steps by their decimal digits. In a very large position the last step can stay behind, for the next look that finds money missing.

For a short at full margin, a call at the high requires equity there to fall below the rounded requirement.
Equality gives no call. Use the unrounded equity from the account, not its printed value.

A fresh shortfall counts the request anew. If the waiting call already has its number, a new call replaces it, and its exits go with it. Recovery alone leaves a waiting call intact. In a native run all orders that waited then go ahead of the call, and what is sent later goes behind it (rule 13). Without `account_closes_wait` a call never waits: it trades at the price of the look that finds it, and the program is asked for its own price once, before the units are fixed. With `margin_call_covers_cost`, which a native run has on unless it turns it off, a call also sells for what it costs itself: its fee, and what its price loses to slippage, to the price grid or to that answer. The cost makes a call larger, but it makes none. A better price makes it smaller. If the part of a step that is cut off then makes a whole step at the price of the look, the call takes that one too.
Make the order at a pause's look, or at its turn if the shortfall was found after a lot.
Then limit it once more, to what is held by now, give it a number and put all exits to sleep.
Making it resets the book. Under FIFO the call is one order.
Under ANY it is a close of its size on every lot, sent by the account, and works like any other close:

- Each lot's exit of the call trades with its own units, as every exit does (rule 13). If a call of the script makes it anew, it gets its claim, at most what the script's own orders leave of the position (rule 10). The count of the call isn't asked again. A new count is a new call and makes new exits. They are made in name order. Each claims its units ahead of the priced exits, which are made anew with the rest.
- The exits wait for the call's turn. A market order that takes a lot's units in the book puts the exit there to sleep, so it misses that turn.
- A later call on the lot, or a cancel by id, makes the exit anew. It goes behind the orders already queued but keeps its claim ahead of a younger close.
- Once the turn has come, an exit that is awake trades in the next round, like an immediate close. It keeps the name of its call.
- The instruction stays on the cover list, so a new lot gets its own exit (rule 16). It ends when no lot is left. While a risk limit holds (rule 22), a call also stays that finds no unit left, because closes of the script in front of it have them all: when one of these is called with fewer, the call gets what comes free (recorded). Once the account's own calls have all units of every lot, a later one only takes its number.

Trade in queue order in the next second round. At the chart close use rule 3a.
If there was no second round, the call joins the first round at the next open.
A competing buy goes before a margin sale, just as in any other round.
Keep the units counted at that pause, even after recovery. The FIFO price test still applies.

At the next smaller open and in the second round at a high, the buy trades before the waiting margin sale.
This holds for market buys and reached stops under both close rules, even after recovery.
Under ANY the exits also take the new lot at the same price.
Under FIFO that lot stays open.
Above the FIFO ceiling only the buy fills at the open.

Under FIFO the equity of the sending look must carry what that look leaves. A script order that trades before the call does not change that limit.
The test is `r(r(equity / rate) / units left) ≥ price`, including slippage. As in rule 19, a left side below zero is no limit.
Failure removes the call and leaves exits asleep. A new shortfall can send a larger call.
Under ANY there is no such test.

Fees alone can leave a shortfall that calls for one whole unit.
Without those fees the earlier fills can still occur without a margin call.
Without `margin_call_without_level` there is no call where no price ends the money, as for a long that covers its whole worth and owes a fee.
The order budget uses the conversion rate at the call, a margin check the rate at the look (rule 17).
For example, at a conversion rate of one with orders on the close, margin exits can trade on the bar after entry with calculation after fills either off or on.
A waiting FIFO call within its ceiling trades at the next open with adverse slippage.
One that fails is dropped.

Suppose a call for one unit waits at the close and the closing calculation sends an immediate close for one lot.
Under ANY with lots of one unit, the call sells every lot, the one being closed last, and the close has nothing left. The age and the name of that lot make no difference.
With lots of two or three, the call sells one unit of the other lot and the close sells the rest of its own.
Suppose the next closing calculation closes everything. The first call then sells its unit of the closed lot at that close, though nothing is missing, and the close of everything trades at the next open.
Under FIFO the call sells the older lot, and the close then sells the younger.
Under ANY if a buy reverses a short, it closes all of it and the call made before that buy does not trade.
Larger calls also take their own size from each lot, all of a smaller one, in name order and not by age.

*In short: the call sells its own size from each lot, all of a smaller lot, in name order; the lot an immediate close names goes last; a buy that turns the position first leaves the call nothing.*

Once collected, the call keeps its side and units. Excess can open the other side.
Under FIFO, exits on lots it cuts are made anew and can trade in that round. Others wait for a look.
A cancel by id leaves the call. A cancel of everything removes it at once.
A later shortfall gives a new place behind intervening orders.

Number calls from `Margin call 0`. Every look at which money is missing, or at which a call found after a lot still waits, takes the next number, made or not.
All fills of a call share its id and the comment `Margin call`.
A script can give an exit that same id. It is another order: neither takes a lot from the other, and a call changes no exit of the script.
A sale sized before a margin cut can still sell the whole original size and leave a short.

Suppose a turn puts a short lot's exit to sleep. The following close gets no units.
A gap can cause both legs of the turn to fail without waking the exit. A later margin call cuts the lot.
Left alone, the exit buys the rest at the call price. Cancelling or replacing it leaves a short to mark.
Only the replacement buys the rest on a later crossing.

`strategy.margin_liquidation_price` shows the level where equity meets required margin.
For direction `d` (1 long, −1 short), margin fraction `m` and absolute position size `U`,
divide closed equity less the open lots' entry fees by `U × (point value × conversion rate)` to get equity per unit.
Sum entry price times units in lot order and divide by `U` to get the average entry price.
The level is `(equity per unit − d × average entry price) / (m − d)`.
Divide by the tick size, round down for a long or up for a short, then multiply by the tick size.
A level on a tick stays there even though equality triggers no call. Without a tick size the level is unrounded.
A flat position, zero margin or no finite solution gives `na`.
At full margin it gives `na` for longs and a price for shorts. Near full margin even negative prices are possible.
The paid entry fee counts. No second fee is reserved.

**22. Risk limits.** Check whether trading is blocked where a script order would be made.
A limit leaves the script's waiting orders in place. They can trade later and open a position. Beside a limit that holds for the rest of the run the others go on: what waiting orders open on later days they close by orders in their own names. A margin call never trades there. Daily loss, drawdown and the daily filled-order limit replace a margin call still waiting to join a round or made at the look after the breach, even if the close waits for the next open or nothing is held.
While one of these limits holds, a margin call makes no order, also for a lot that a waiting order opens later. The numbers go on (rule 21), also at the look that sends a limit's close. Under ANY each call that is found at that look (recorded) or after it keeps its units of each lot, like any other close, while some are left in front of the lot's first priced exit (rule 10). Nothing is made up for when the limit ends; an order comes with a later call.
Calls made after it don't trade, for the rest of the run or, with the daily limits, of the day. Under a limit for the rest of the run one exit on a lot therefore keeps the units of all such calls in a row.
Without `risk_limits_stop_calls` every later call goes on, a margin call and an exit too, and its fill is asked for what it would open. Then a limit that holds also ends the questions of the others: of all of them for the rest of the run, or of the other daily ones for the day.
A daily block ends with the next day's first bar. Drawdown and consecutive losing days block trading for the run.
On a chart with extended hours a half day begins with its first early bar like every other day, and the three daily limits count from that bar.

Drop new entries and plain orders during the block.
A call with another function, kind of price, group or group name than the waiting order of its id takes that order away before the limit is asked, whatever the position is. A call that has all of them the same would change that order. The limit takes an entry's own units. If nothing is left, with no position or one on its own side, the call comes to 0 and the order goes. It goes at a plain order called with 0 units too. If the units that end the other side are left, also for an entry called with 0 units, or the call is a plain order with units, the change is refused and the order stays as it was: price, units and place (rule 5a).
Keep exit instructions without an order while the limit holds, also for a lot opened by a waiting entry, and under ANY closes in the same way. After that, a kept one gets its order at the next look at its lot (rule 10). Under FIFO a close called while the limit holds is gone. A close at a price that is an order of its own sleeps in the same way: called there, armed there by its entry, or there when the limit's close is made. The same looks wake it: a call for a close of its lot, a cancel, a better price of a trail on the lot, a fill that takes units from it. One look wakes all of the lot, and they get their turns in the order in which they began (rule 12g), also the one whose call has brought it. Where a cancel wakes those of several lots, the lot opened first goes first. Where the limit only blocks openings, one that has its units keeps them: its price can be moved, and nothing takes its place. Beside a script no such close sleeps. There the limits are the script's, and they bind its calls alone: what a host sends trades on behind them, whether it opens or closes, until the limit's close has taken its lots.
A repeated waiting exit sets the terms for a new lot on the next day. The trail of an exit kept without an order is like any other: it starts and improves by rule 12, in a calculation too, and the path pauses at its start once for each place (rule 2), during the block and after it. When an older lot of the same call leaves, the younger exit gets its place and with it only the note whether that pause is used. The best price stays when the exit gets its order. An exit that has its order when the limit is reached keeps its pause.
An exit without units that gets its claim back during the block has such a trail, too.

The position cap limits new entries (rule 4). Standing above it alone sells nothing. The next entry call on that side opens a lot below zero for what stands above it, unless the side is barred or the `pyramiding` limit is reached.
The four account limits close the position in these ways. A limit's close is made once, at the look after the round that reaches the limit, for everything held then, and it is never resized. A list of what waits shows it from the fill that reaches the limit, without units, until it is made. The looks at the end of a bar count too. With nothing held none is made, and what opens later stays. What that round has already collected still trades first, a margin call too. An exit that has its order when a limit is reached keeps it as it was made, even when another fill has cut its lot, so it can close the lot and open the other side. The next look after the limit gives it the units of its claim again (rule 10; derived). A margin call that only waits for the next round goes, but not at the end of the last losing day (see there). When several limits are reached before the look, they share this one close, and the limit reached last signs it. A look makes no second one while a limit's close waits: the first keeps its name, its units and its place. By one fill they are noted in the order daily loss, drawdown, daily filled orders. Without `account_closes_wait` the close trades at the price of the look that finds the limit reached.

- **Drawdown.** The largest drawdown is counted only at fills that end units. At such a fill the equity (its booked price, every result and fee booked, the open lots at that price) is the new peak if it is the highest so far; the capital is the first peak. Without `drawdown_behind_closes` it is counted at the opening of a bar ahead of the orders there, behind each fill and at the closing calculation, and the peak is the highest equity of all these looks. If it lies below the peak by the limit or more, the limit is reached; a limit in percent goes by the rule under daily loss. If the same fill also reaches the daily filled-order limit, the close is that limit's. The order trades in the second round here, at the next extreme after a fill on the way, or at the next open after a closing fill. After an immediate close it trades with the other orders of that close, if orders fill on the close. A fill that ends units asks for the drawdown when all its lots are booked, before the exits of the lot it opens are made: a drawdown it has reached gives them no order. The count of filled orders is noted last, behind them: the new lot's exits have their orders and trade on the rest of the way.
- **Consecutive losing days.** Compare end equity, including open profit, with the previous day's end. Without `loss_days_count_open` a day is lost if its closed trades have lost, whatever the open lots are worth. A finite non-losing day resets the count. Allow entries while the count is below the limit. The limit is reached at the end of the last losing day, and its close is made there like that of the other limits, for the units then held, also beside another limit's close that still waits: both trade, and the second one turns the position. It trades in the next opening round by its ordinary place. Under FIFO a close of the script and a margin call that wait there trade first, and the limit's close keeps its size, so it can open the other side. Under ANY such a close is an exit on each lot and falls asleep with the others: one order takes all (for the margin call derived).
- **Daily filled orders.** Count each filled order once. A limit is reached when the count stands at or above it, whichever of the two has changed. The fill that reaches it only notes it. The close is made at the next look at a pause, never between two prices of the way, for everything held there, and trades in the second round (recorded). Other market orders at the open trade before its second round.
  If an earlier order in the same round reaches the daily filled-order limit, a margin call already in that round still trades its full size and counts as a filled order. The limit's close takes whatever is held after the call.
- **Daily loss.** Set the day's base to the equity at its first look, after the session's opening fills, including any carried close; do not test those fills. That first look already asks for the daily loss, held or not.
  The account has one price: that of its last look, or the booked price of a fill since then. The daily loss is asked each time this price changes while the position isn't 0, at the day's first look, and after every single lot of a fill. Open lots that add up to nothing don't bring the question at a new price (recorded). The look after a fill doesn't see the result and fee of its last lot yet. The margin call looks at every halt and after every lot.
  Without `day_loss_at_each_price` the base is the equity at the opening of the day's first bar, ahead of the orders there, and the daily loss is asked at the opening of a bar, behind each fill and at the closing calculation.
  At a later halt the daily loss is looked at after that halt's fills, and only while the position isn't 0.
  A fill brings a look after every lot it closes, cuts or opens, even the last lot out.
  A limit in cash is reached when the base less the equity is at least the amount, on a day whose base is above zero. On any other day it is not reached, however far the equity falls. Without `day_loss_needs_equity` it counts on every day. A limit in percent ends the trading unless what was lost is below `base × (percent / 100)`, the percent divided by 100 first; a number that is missing ends it as well. Then close everything after the halt's fills in place of a margin call (rule 21).
  A limit that is reached on the way has its close at the next halt. A close sent after the closing calculation trades at the next open before limits, even in a new session, or with the orders on the close if an immediate close has brought it.
  New calls stay blocked for the day, but waiting orders can fill and this limit will not close what they open.
  Live, a close sent at one state trades behind the calculation there or, without one, at the next price at which the orders are matched.

A loss to negative infinity counts as a losing day.
A later undefined change does not add a loss or trigger a limit in cash. It does trigger one in percent: on the daily loss at any look, on the drawdown at a fill that ends units.

A call of `strategy.risk` is a declaration of the whole script. It holds from the first bar on, wherever its line stands (recorded): the converter sets it before that bar, unless its value needs a bar.
For the position cap, drawdown, daily loss, daily filled orders and consecutive losing days, each script call stays in force for that run, even across bars and days.
Every risk limit can only get tighter, the allowed direction too. The tighter value stands in either order, including when the host set the first limit. Cash and percent stand separately. The first limit reached acts.
Before a run, the host's last setting in each unit replaces its earlier setting, even if wider. The next run starts with the host's settings alone.
For consecutive losing days (rule 22), a limit of zero stops the run with `RE10001`. Zero gives no report. A literal `-1` fails to compile with `CE10039`.
With `int(na)` the count comparison fails from the first day. With one, the first losing day trades in full.
For daily loss and drawdown, `na` adds no limit. Zero or a negative number stops the run with `RE10001`.
Without a call there is no position cap. In `strategy.risk.max_position_size` a size of zero or below stops the run at the call with `RE10001`, even before trading starts. So do `na` and an infinite size (recorded; only the number of their error isn't known). A finite size is counted in steps, however large it is.
An order at a price opens at most the whole limit. Entries that wait under other ids don't count.
Without a call there is no daily fill limit. `strategy.risk.max_intraday_filled_orders(na)` sets a limit of one: the first fill each day sends the limit's own close, and later calls that day do not trade.
The tighter count stands in either call order. A zero or negative count stops the run with `RE10001`.
Positive infinity adds no limit for daily loss or drawdown, in cash or in percent. A missing or unlimited setting cannot lift a tighter limit.

**23. What the calculation sees.** A calculation sees the fills so far, including their effect on the position and account.
Use the price here for sizing. After fills, the chart bar and volume are already final, even at the open.
Pine restores `var` to the end of the preceding bar and keeps `varip`.

When an entry and a margin sale trade at the same open, the first calculation after fills sees the whole entry.
The margin sale and a new market order then trade there.
The next calculation sees both fills.

**24. Calculation on every history tick.** With `calc_on_every_history_tick`, calculate at every open, extreme and close whether anything traded or not. In a live run only the bars given at the start have history ticks.
Calculation after fills adds nothing to this schedule. The chart shows the open, the extremes so far and this price as the close.
In both historical schedules `barstate.isconfirmed` and `barstate.isnew` are true.

Historical requests give the closing calculation's values throughout the chart bar.
On a higher timeframe, lookahead off switches to a period on the chart bar whose close reaches the period's end, or on the next chart bar if none does. Lookahead on gives its final value throughout.
On a lower timeframe the choices give the last and first smaller bars respectively.
`request.security_lower_tf` gives the whole array in order.
In a gap on another symbol, use `na` with gaps on and keep the preceding value with gaps off.

## The report

**25. Where the report begins and ends.** Begin at the start of the returned range, even if the export starts later.
Use `returnedRange.from`. Pine counts the first admitted bar as zero. Earlier calls never run. No order from them waits at the first open.
A report over a range has as its first bar the first one that opens at or after the start, and as its last the last one that opens at or before the end. The bar that holds the start isn't calculated (recorded). A range on the chart also has a bar of days, weeks or months whose trading date isn't before the start (recorded). The engine follows the report over a range. A run takes the bars that it is given, so whoever gives them cuts the range.
With orders on the close off, a market entry called at the first admitted close fills at the next open.
If the list shown starts later, earlier entries can be left off that list.
Their effect on the position, money and table of names remains.

On historical bars every fill carries the chart bar's opening time, with or without the magnifier.
Pine reports that same time for entries and exits. The smaller bars decide the walk, not the timestamp.
On the same bar keep trades in the order they settled on the walk. Do not sort them again by their labels.
What one price brings beside its trades (a stop that is reached, a trail that starts) is recorded by the age of its orders, and never across a trade.
Name order creates the exit orders for held lots. The queue then orders the fills, and FIFO or ANY assigns each closed part.
Read the report by trade number, exit row then entry row. The order of group reductions can change which lots close. It does not permit a shuffle of the report.

At the end of the historical range, the report marks open lots at the chart close.
This holds even when the last smaller close differs.
The full report can include a marked open trade even if a closed-trades export omits it.
A mark is not an exit fill.

Account run-up and drawdown start with the low and peak both at initial
capital. Closed money includes realized profit less every charge paid,
including charges on lots still open. Open profit is gross.

After each lot opens, closes or is cut, use its booked price, including
slippage. Add only positive open profit to closed money for the high
and only negative open profit for the deep. Lower the low with the high
and raise the peak with the deep. A lot that opens without a fee leaves the closed
money where it was, and against an open loss it doesn't lower the low (recorded). Then compare `high - low` for run-up
and `peak - deep` for drawdown. Each lot counts separately, even when
one order takes several. A crossing between halts gets only this comparison.

At every account look, mark any remaining position at the path price
without slippage. Positive open profit lets equity lower the low. Without
one, also at exactly zero (recorded), equity can raise the peak. Then compare `equity - low` and
`peak - equity`, where equity is closed money plus open profit.

TradingView's report takes a price of exactly zero for no price (recorded).
What is open counts as nothing there: in the largest run-up and drawdown, and
in the `strategy.openprofit` and `strategy.equity` that a script reads.
In the report a trade that closes there has a profit of 0 and is neither a
winner nor a loser, long or short. A script still reads what it has really made:
no recording shows TradingView's answer there. The
account keeps the real money, so sizes, margin calls and the equity behind
such a close go by it. For the run-up and the drawdown there is no look at such
a price, and a lot booked there counts with the closed money alone. A trade's
own largest loss does count that price.

The open, both extremes in path order, the close and the first visit to
a trail start all give this look after their first round of fills.
Count equal prices at distinct halts and use smaller bars when present.
An ordinary second round adds only the lot comparisons. A new trail
start at that price has its own halt.

After the closing calculation and immediate fills, the account looks at
the close again. With orders on close, it also looks after those orders
trade. Keep the largest comparison in each direction. Trade excursions
and risk limits have their own calculations.

In percent each look has its own number, and the report keeps the largest:
the drop as a part of the peak, 0 where the peak is not above zero, and the
rise as a part of the equity it ends at, none where that is not above zero.
Below zero one step more counts as a run-up in percent, though not in money:
when a lot lowers a low that is below zero already, the step as a part of the
low before it. From -100 to -150 that is 50%. An open loss doesn't count for it,
and a low of exactly zero gives no number (recorded, 46 accounts).

A closed trade's profit in percent is its net profit divided by its cost, and the cost counts at the rate of the exit: entry price × size × point value × that rate, plus the entry's commission. With `ten_digit_money` this profit is worked out from both prices instead of the money that was booked: the trade's value at the exit less the one at the entry, for a short the other way round, less the exit's commission and then the entry's. It can end in another last digit.
Its largest rise and largest fall in percent are the largest of what the account sees at its looks, and at each look the move and the cost both count at that look's own rate. Both are worked out for one unit with its share of the entry's commission, in a script's run for the symbol's smallest quantity where one is declared. With `ten_digit_money` that share is rounded, so the quantity decides the last digit.
`docs/pages/report-schema.md` says how the trade list shows its numbers in 32 bits and what a trade's own run-up and drawdown count, `docs/pages/live-surface.md` which bar a script sees as the last one.

## Known differences

A difference to TradingView belongs here with its rule, and so does a place where the engine does something else than this page says. The few rare ones that are known stand among the known issues of the [change log](../CHANGELOG.md).
