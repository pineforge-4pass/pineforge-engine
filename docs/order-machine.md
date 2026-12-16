# The order machine

This document describes how the engine handles a strategy's orders, from the call to the fill.
TradingView's recorded output is the reference. A rule that gets a recording wrong has to go.
“Derived, not measured” marks a prediction.

The machine does not depend on any strategy or on any language.
Pine maps calls to events. No pattern of Pine calls shapes the machine.

## States

There are **6 states**, two each for an order, a lot's exit and a standing instruction.
Each one is here because a machine without it gets a known case wrong. Nothing else is a state.

| State | Why it exists | Rule |
|---|---|---|
| Order working | An identical order called again on a later bar keeps its place ahead of a rival and only takes the new comment. | 5 |
| Stop-limit armed | After the price leaves the stop, a return to the limit can fill without touching the stop again: a reached stop-limit stays a limit. | 5, 13 |
| Exit working | Each lot can have a different claim, and a stop and limit with independent places and reductions. | 10, 11 |
| Exit asleep | A close silences the exits of its lots, also when it then does nothing, without losing the plan that can trade after a cut. An exit that wakes gets a new order at the back of the queue. | 7, 10, 11 |
| Instruction covering lots | An exit covers the open lots of its entry and every lot of that id that opens later, until the position is flat or turns. | 9 |
| Instruction waiting | An exit sent while no lot of its entry is open waits for that entry, and can fill as the lot opens, though the position was flat at the call. | 9 |

## Marks

There are **7 marks** across the book, the run and the account.
A mark is a fact the machine remembers inside a state. Each one is here because a known decision depends on it.

| Mark | Why it exists | Rule |
|---|---|---|
| Trail started (`best`) | A trail has no stop before it first looks at a price at its start or beyond; from then on it keeps the best price it has seen. The same return price can hit a stop after activation but not before. | 12 |
| Start visited (`halt`) | Each trail start makes one pause of its own, the first time the price is there. A younger trail inheriting a spent pause must not give the orders another turn at that start. | 2 |
| Limit passage (`first_leg`) | A limit fills at the first print at or beyond it since its placement. A new limit can take the jump's destination while a resting limit at the same trigger books its own price, so an order and each working exit leg remember their first passage. A stop-limit's limit starts its passage at the point where its stop is reached, so the jump that reached the stop is not its own. | 13 |
| Exit id spent on a lot | After an exit has filled on part of a lot, another call with that id does not trade on that lot again. A later lot of the same entry still takes the exit when that lot fills, sized on that lot. | 10 |
| Margin call waiting | A sale due at the next opening still trades in queue order even if the account has recovered. | 3a, 21 |
| Fill since calculation | A fill along the way can cause a calculation at the next pause, while one after the closing calculation cannot carry into the next bar. | 2, 3 |
| Trading stopped | A risk limit that is reached blocks new calls, while orders already waiting can still fill. | 22 |

### Not states

These are values that a rule reads. They change what happens, but they need no state and no mark:
- an exit leg with a distance but no price: the leg is there and has no level (rule 12);
- a trail offset below one tick: it is no distance, so the stop stands at the best price and the next round at that price fills it (rule 12);
- an order price of 0, or below 0, at sizing: no fill, or an error at the call (rule 18);
- a size given in the call, a cash amount or a percent of equity: each is a way to give the size (rule 18);
- the id of a close: a name made from the call's place in the script, the same on every bar (rule 5);
- a symbol fact that the data leave out: one fixed rule fills it the same way for every symbol;
- market, strategy and run settings: values, as the section below says.

## What the machine keeps between prices

- The open lots, oldest first. Each has an id, signed units, original units, a booked price, exits in order and spent exit ids.
- Working orders, each with a key, price, queue place and a target that distinguishes a plain order, an entry and a close with a scope.
- The book: the lots as they would be if the market orders of this calculation had filled already.
- The cover list holds standing exit instructions, including closes and the margin call's market exit under ANY.
  Each exit keeps its plan, the last call's terms and each order's record (rules 10 and 11).
- The table of names as it grows, and the groups found by name and kind.
- Each trail's best price and the start pauses its call has had.
- Closed results, fees paid, the waiting margin call and the number of calls made. The account also keeps the day's base, order count, run of losing days and any stop on trading.

If the same position, orders, money and price lead to different actions later, a recording must show what the machine needs to remember.
A market, strategy or run setting is a value. How Pine expresses it belongs in translation.
A case without an explanation stays open. It gets no flag or state of its own.

## Inputs and events

The machine takes events in order. Pine supplies names, sides, prices, quantities and settings.
The machine treats each id as a name.

A host can supply a settings override. A risk call does not send one (rule 22).
The engine treats this **settings override** as an input event.
This is an interface decision. TradingView never changes a setting during a run, so no recording can show this event.

A FIFO close stays one order (rule 7).
The event adds no state.

**Tick tables.** Every order price and tick distance uses the declared tick, even across a change of band (rules 1 and 13).

*Recorded on TradingView 2026-12-13.*

This reading covers Pine's single band with the declared tick, not the grid a native application supplies at the start of a run.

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
After `strategy.close("")` or a close of all lots it reads `Close position order`.
Reports, stream actions and the script show the same name and keep any supplied comment.
The label does not widen the scope.

*Recorded on TradingView 2026-12-13.*

Pine checks the call's own size when it makes an order. That includes a calculated size.
Above `1e12` units it stops with `RE10024`. Equality passes.
On a turn, check before adding the opposite position.
Pine refuses a negative request with `RE10024`, except that `strategy.exit` takes the magnitude of `qty`.
For an entry or plain order, `qty = +∞` asks for the default, with or without group cancellation.

A position cap of zero stops the run with `RE10001`. A negative literal fails compilation with `CE10039`.
For a positive cap, take the shortest decimal that represents the same double.
Count the symbol's quantity steps in it. Read the low 64 bits as a signed integer.
Convert that count to a double before multiplying by the step. Apply rule 4 to the result.
At `1e100` the count wrapped to zero. A wrap can also give a negative buy (rule 16).

In the recorded cases, a limit or profit set to positive infinity filled at the next open.
With a matching lot or waiting order, an overflow in `trail_points × tick` counts as an omitted distance.
A finite negative distance counts as given. A negative `trail_offset` counts as zero.
Pine accepts slippage from 0 to 1000000 ticks.

*Recorded on TradingView 2026-12-13.*

If `strategy.exit` omits every price argument, Pine refuses to compile it with `CE10042`.
The Pine translator must reject the call before generating code.
No call reaches the machine.
Only the compiler error was recorded; there were no fills or trades to compare, and generator output was not tested.

*Recorded on TradingView 2026-12-14.*

Pine prints `na` for both an overflowing exit level and an explicit `na`, even though their fills can differ.
That label belongs to the print layer.
The machine never sees it and keeps no state for it.
The comparison covered printed labels, fills and positions, not pending orders or Pine's internal value.

*Recorded on TradingView 2026-12-14.*

## Rules

The numbered rules describe the walk through a bar, the calls in each calculation, the fills and the account.
The same rules apply across strategies. References use the numbers in this document.

## Words

- A **point** is one price the machine looks at. A **pause** is a point where the trails and the account look too.
- A **round** is one pass of fills at a point (rule 13).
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

With the magnifier, skip empty intervals in which nothing traded.
Jump from the preceding smaller close to the next actual smaller open.
A resting stop crossed on the jump fills at that open, before slippage.
So does a reached stop sent at the preceding smaller close.

*Recorded on TradingView 2026-12-13.*

**Prices on ticks.** On the Pine path use one tick throughout: the symbol's declared `syminfo.mintick`, or `minmove / pricescale`.
Neither the first opening band nor a change of band replaces it.
For a fill at a bar print, count ticks by `floor(raw / tick + 0.5)`. Divide first.
Pine reads `count × tick` in double arithmetic. Keep the last bit when comparing a trail's best price (rule 12d).
For a finite stop or limit, put the level on its tick by rule 12a. Count the bar's extreme in whole ticks too, using `floor(price / tick + 0.5)`.
Compare those tick counts to decide whether the order was reached. This held whether the product rounded above or below the written decimal. One tick short did not count.
Buy stops and sell limits filled when the high reached their tick; sell stops and buy limits filled when the low reached theirs.
A raw price comparison missed fills in both rounding directions.
Rule 13 covers a level that overflows.
Mark the account at `count × tick` (rules 1 and 17). Use the raw chart prices to choose the first extreme and update a trail's best price at a print (rule 12b).

Put a finite limit, stop or trail start on the tick farther from the market.
Keep fractional distances until the level is found, except for the trail offset (rule 12).
For `profit` or `loss`, first form both products in double arithmetic: the entry price is the lot's entry tick count × tick, and the distance is the requested number of ticks × tick.
Add the distance to the entry price or subtract it, then count the result like any other exit price.
Multiply the tick count by the number of price steps per tick to get a signed 64-bit whole number.
If the host supplies only a tick, use one step per tick in this product.
For an exit's finite limit or stop, multiply the count by the price step and count the result again.
With a declared scale, compute `1 / pricescale` as a double first, then multiply by the count. Dividing the count by the scale can change the last bit.
Huge sums and products wrap at 64 bits, so the level can change sign.

There is one allowance. It needs the symbol's `pricescale` and `minmove`.
With only `minmove` and a tick, divide `minmove` by the tick to get `pricescale`.
If neither field is supplied, the scale is missing market data. The tick alone cannot identify it.
With only a tick, the engine uses 10 raised to the number of decimal places in its shortest decimal spelling; this is an assumption, not a rule.
Count the level in scale units: `y = price / (1 / pricescale)`.
Let k be the last tick passed, a multiple of `minmove`.
Going up, if `y − k ≤ 0.01 / pricescale`, keep k. Going down, use `k − y`.
Compare the difference in doubles, including equality. Subtracting the allowance first can lose the deciding bit.

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

**Rules 12a and 12d.** The machine holds a level as its count of ticks.
The trade export books `count / pricescale`, and Pine reads `count × tick`.
Reaching is decided on the count: an exact touch reaches under either spelling, with no extra tick.
Any distance required by rule 13 still applies.
The comparison covered stop and limit fills, exported prices and Pine's entry prices on decimal grids with `minmove` equal to one.
It did not establish the price booked for a trail, the value used for money or how other grids report a price.

*Recorded on TradingView 2026-12-14.*

**With smaller bars (the bar magnifier).** Walk each smaller bar in turn by rule 1.
Between two smaller bars the price jumps, and a smaller bar's open is an open like the chart bar's.
Compare the chart open with the first smaller open before rounding.
Equal prices give one open even at different times. If they differ, the chart open comes first.
Trails and groups act there, but there is no second round there.

Even a flat smaller bar has its open, both extremes and close.
If the last smaller close differs from the chart close, visit it and then jump to the chart close.
A stop at the smaller extreme can fill there. One passed only on the jump fills at the chart close before slippage.

The recorded intervals are 2 minutes inside 15 minutes, 5 inside 30, 10 inside 60 and 60 inside a day.
Use the minutes that traded in each two-minute interval. Borrow none.
An interval across two chart bars belongs to the second even if only its earlier minute traded.

*Recorded on TradingView 2026-12-13.*

A margin call found at a separate chart open or at a smaller close followed by an open waits for the first round at that next open.
In that round, the margin call joins rule 13's one order as a market order by its place in the queue.
A market buy or a reached buy stop fills before a waiting margin sale there.

*Recorded on TradingView 2026-12-14.*

**2. A pause.** The open, both extremes, the close and the first visit to a trail's start give pauses.
At a pause:

- a. Fill the orders reached here (rule 13).
- b. Check whether a remaining trail stands at its start tick for the first time.
- c. All trails look. Their stops can move. Nothing trades in this step.
- d. The account looks. Making a margin order puts every exit to sleep. Under ANY they are made anew at once, behind the call's own.
- e. The script calculates if due.
- f. Run a second round here, even if the script sent nothing. Include waiting margin orders, new orders and moved stops. Skip this round at a separate chart open and at a smaller close followed by a jump. Rule 3a decides at the chart close.

If b finds a start, run another round at once. Repeat a to d before the script calculates.
Do the same after f while another trail first stands at its start here. A start alone brings no calculation.
Other prices along a move get only a round of fills.

Trails of one call with the same start stand oldest first. Each place gets one start pause.
When an order goes, the younger trails move up and inherit the pauses of those places.
If the older stop sells at the close that tightens the offset, the younger trail inherits its spent pause.
Jumping over a start or booking a lot there does not spend it.
A call exactly at the start in the closing calculation spends it. Inside the bar the pause still comes after the second round.

*Recorded on TradingView 2026-12-13.*

**3. When the script calculates.** The script always calculates at the close of the bar.
With `calc_on_order_fills` it also calculates once at an open or extreme if anything filled since the last calculation.
A margin fill counts. A fill on the way waits for the next eligible pause.
Fills after the second extreme share the closing calculation. What trades after that brings none.

With smaller bars, apply the test at a separate chart open and at the smaller opens, extremes and closes.
If the last smaller close differs from the chart close, calculate there when due, without a second round.
Orders sent there can fill on the jump before the closing calculation. Equal closes share the calculation.
From a separate chart open or a smaller close followed by an open, orders wait for the next open.
A margin call found there joins the first round at that open (rules 1, 13 and 21).

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

**3a. The close of the bar.** After the closing calculation only a waiting margin call and immediate closes trade, in queue order.
Under FIFO the waiting call is one older order. A close sent by that calculation still trades the units it took from the book.
Under ANY each lot's exits trade by the place a look last gave them. A close makes the exits on its lots anew, so there the call's exit moves behind those on other lots. The close gets what the call's exit leaves.
If that is anything, its play puts the call's exit there to sleep. A later call that makes the lot's exits anew wakes it, and after a closing calculation it trades at that same close.
Then the account looks, then all trails look.

With `process_orders_on_close`, run a second round at the close.
Take the pause of any trail first standing at its start. All trails look again, then the account.
Otherwise the orders wait for the next open, including a margin call sent only now.

*Recorded on TradingView 2026-12-13.*

## The calls

**4. Units of an entry or a plain order.** An order's own size is fixed at its call and cut down to whole quantity steps. See rule 18 for default and explicit sizes.
`strategy.entry` trades its own size q plus |P| when P is on the other side.
Sizing reads the free units as they stood when the calculation began, after the plays of the orders already made in that calculation. Units an already-issued call holds while it waits are not subtracted.
On its own side it gets nothing once N reaches the `pyramiding` limit.
Check the funds before this limit. Neither the lot limit nor the size is worked out again at the fill.
Several priced entries may therefore trade in one bar.
At a limit of one lot, a priced addition called before a close was refused. Calling the close first could free the place.
A same-side retry while still at the limit failed with either id.

The projected entry position is capped at the smaller of `1e12` units and the translated position cap.
On a turn this limits the resulting position. The whole fill can be larger.
The direction limit can leave just the part that closes.
A plain order trades its own size without these entry limits.
Below a step either call has no units of its own. An entry against P still closes it.

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

**5. One id, one order.** Among entries, plain orders and FIFO closes, each id has at most one working order.
The orders of individual exits belong to their lots.
First check the side. If an entry or plain order would change the side of a pending order under that id, refuse the call.
Pine stops with `RE10028`. Cancel first or use another id.
In the earlier recordings the script changed the requested side on a later bar while the order still waited.
TradingView refused the change on a working limit and an unarmed stop-limit for `strategy.entry`, and on an armed stop-limit for `strategy.order`.
*Derived, not measured: rule 5d leaves the waiting order untouched. The error ends the run before a later fill can show this.*

Otherwise judge each call like a new one:

- a. **No units:** place nothing and remove the older order. Rule 7 covers closes. A refusal for funds alone keeps the old order if function, kind, group and group name match. A stop-limit keeps its size and any progress past the stop.
- b. **Same function, group, prices and units:** take the new comment and keep the queue place, even on a later bar. A stop-limit whose stop was reached stays a limit. At market the group name must match the previous call's too.
- c. **At market again in the same calculation, with the same function and group name:** correct the order without asking the lot limit again. Play only new units less old into the book. A positive difference buys, a negative one sells, whatever the order's side. Different units send it to the back. A close still favours the lots named by the first call.
- d. **Anything else:** make a new order for its full size at the back. Remove the old one. Its cancel group goes too unless the new order has units and the same function, kind and group.

After a fill, with no order waiting under the id, the other side is a new order at the back.
In either direction after a limit or stop-limit filled, a tied order already on the new side filled first.
A held lot does not prevent this. An entry reverses by rule 4. A plain order trades the request alone.

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

Rule 5d has one exception inside a calculation: the first call of an id sets the order's place and the last call sets its size. Once the order has rested, a change of units or price sends it to the back, and changing them back does not bring it forward. The comment follows the last call.
Changing sides under a pending id stopped the run with `RE10028` for both `strategy.entry` and `strategy.order`.
This covered a market order still waiting in its own calculation, a plain stop, a limit and both armed and unarmed stop-limits.
TradingView also refused the change for a waiting limit, stop or stop-limit in the recalculation after a fill at the open.
Switching from `strategy.entry` to `strategy.order` or the reverse also failed: the market calls came in the same calculation and the stop calls in separate calculations.
The stopped runs showed the error, not the fills, queue order or surviving book.

When the entry limit left a stop with no units, no order waited under its id (rule 5a).
A call on the other side placed a fresh order, whether it came in the same calculation or on the next bar.
An older order tied at that price filled first.
The fills showed the new order's priority, not its internal identity.

*Recorded on TradingView 2026-12-14.*

**6. Into the book.** Play a market call into the book at once, as if it had filled.
Use the oldest lots first, except that a close takes the lots of its id first.
Under ANY it takes its own lot first. Any excess opens a lot in the book.
The exits of every lot that loses units in the book fall asleep.
What an older order played stays in the book when that order goes.
A priced order is never played, even if the price has passed it.

Reset the book to the open lots at the start of each calculation and after a cancellation as in rule 8.
Reset it also when a margin order is made. Finding a shortfall alone does not reset it.
Under ANY, then play the margin call's market exits into the book as for a close of all lots (rules 7 and 21).

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

**7. Closes.** A close's scope is the open lots of the entry id it names; for `strategy.close_all`, every lot.
All exits of the scope's lots fall asleep, also when the close then does nothing.
Only lots open at the call count. For a lone negative lot, FIFO makes one order sized from P; ANY places nothing. Below one step, use `qty_percent` if given, otherwise everything in scope.
At exactly one step, use the given quantity.

- **FIFO:** make one order. Take the least of the request, the scope's holdings and what P still shows on that side. A share uses the combined holdings left, with at least one step. With no units, or fewer lots in the book than in scope, do nothing and keep any older close. The close takes priority over earlier exits.
- **ANY:** use a market exit per lot. It does not wait for a matching lot. Put it after earlier closes but before priced exits. A quantity applies to each lot. A share uses that lot's opening size. Play it into the book when called, woken or born. Play only the difference on a change of size. It does not put itself to sleep or put the other exits to sleep at the lot's birth.
- **Immediate close:** at the bar close it trades by rule 3a. Without units then it waits for a calculation that supplies them. In a calculation after fills it is a market order like any other.

Under FIFO a large request can be cut to a smaller holding before the size check.
For an exit, including a close under ANY, an oversized quantity stops the script when an order is made for a held lot.
A computed percentage close or close of all lots above the bound stops it too.

A pending limit entry with the same id neither delayed nor resized a close, in either call order.
With calculation on every historical tick, the close traded in the second round at the open or extreme where it was sent.
Under FIFO a close for one unit took it from the oldest lot.
A close of all lots took every lot.

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

For ordinary sizes, `strategy.close` beside a market entry of the same id used only the lots open at the call.
`strategy.close_all` also used only open lots.
While flat, neither close traded.
One calculation later the new lot counted if the entry had filled.
Only the earlier lots counted when the close preceded the entry; the close was not sized at the fill.
A named close called while flat did not wait for a later fill of a pending limit or stop.

*Recorded on TradingView 2026-12-14.*

Under FIFO, a close of a lone negative lot buys and adds a positive lot.
A close naming that entry, an explicit close for the full size and `strategy.close_all` each bought the offsetting quantity.
The position became flat, but both lots stayed open and no trade closed (rule 16).
Only the first close bought, in either call order, whether the calls came in one calculation or on successive bars.
With orders on the close enabled, the buy filled at the close; otherwise it filled at the next open.
A close naming a different entry did nothing.

Under ANY, the close is a market exit for each lot.
No exit leg on a negative lot fills, so the close places nothing.
Even one calculation later, none of the closes filled.

The close rule decides the outcome.
The id keeps no memory of earlier orders.
When the script submitted a wrapped entry while flat, no close in that calculation joined the entry's fill.

The comparison covered the order of fills, signed sizes, relative timing and prices, the position, the number of open lots and the change in closed trades.
It excluded absolute dates and prices, the new id labels, profit and loss, and cleanup.

*Recorded on TradingView 2026-12-14.*

**8. Cancels.** `strategy.cancel(id)` removes the working order and all standing instructions of that id.
On each lot remove only the first matching exit, even one left by an ended instruction.
An entry's id does not reach the order that closes it.
Removing an order in a cancel group takes the other members with it.

Look at every lot's exits with the book as found, even if the cancel found nothing.
Then reset the book only if an order or a still active instruction went.
`strategy.cancel_all` removes every working script order, exit call and exit. It always resets the book.
It takes a waiting margin call away at once. A cancel by id never does.
A drawdown or daily-loss close still trades after a cancel of everything in the same calculation.

*Recorded on TradingView 2026-12-13.*

## The exits

**9. What an exit covers.** An exit covers the matching lots now open and those opened while the instruction lasts.
With no entry name it covers every lot. With no matching lot it needs a matching working entry or plain order.
Without either, the call is nothing: check no argument and refuse nothing. The same exit id and entry name keep their place among the calls.
Named and unnamed instructions of the same exit id can stand together.

Closing a whole lot ends instructions naming its entry. Exits on other lots stay.
If a named leg closes its own lot and leaves no lot of that name, end the unnamed instruction of the same exit id too.
Another order closing the lot while the position stays open does not do this.

An exit id that takes units is spent on that lot. It gets no new claim, even after a cancel.
An order already standing can still trade before the next look.
An exit whose prices all evaluate to `na` at run time reserves units but neither trades nor holds a group.
When only some prices are `na`, the other legs work.

Walk the lots in name order, oldest first within an id.
For each character update `h = 31 × h + character code` over 32 bits, starting at zero.
Use `(h xor (h >> 16))` modulo the table size. Lowest place first. A new id goes to the front of a list.

Start with 16 places. Each time a fill looks up an entry id, even one already placed, it first doubles the table if the ids already placed number more than three quarters of the places.
A fill looks up its entry id when it opens a lot and when it closes a lot whole, even if another lot of that id remains.
Both paths use the same comparison: with n ids placed at P places, double when n > 3P/4.
A strategy.exit that names an entry id looks it up when the call is accepted, even if its order waits for a fill. A strategy.close looks up its id at the call when that id has an open lot. A partial close looks nothing up.
A partial cut, waiting order, cancellation, close-all call or passing bar does not.
A call that takes several lots takes them in the table's order as it stands when the call is issued; the growth its own whole closes cause changes only later look-ups.
An id enters with its first lot, or earlier with the first accepted strategy.exit that names it. No id leaves during the run.

Eight names at one place double the table at once below 64 places. At 64 or more, make that place a search tree.
Keep its root first. A new name follows its parent. Do not walk the names in sorted order.
On doubling, a split half with one to six registered ids becomes a list in its existing order.
Rebuild larger halves as trees. An unsplit tree keeps its root.
Replay look-ups to restore the order. Distinct names alone can miss a doubling.

*Recorded on TradingView 2026-12-13.*

**10. Units of an exit, and the look at a lot's exits.** A new lot gets one exit per covering call, named calls first.
Two places may have the same exit id. On an open lot, change the first matching exit or add one at the end.
At each look remove spent ids before dividing the lot.

A plan asks for the whole lot, a share or a quantity. A quantity applies separately to each lot.
Count a share from the lot's original units. Cut it to whole steps, with a minimum of one step.
For an exit, take the magnitude of `qty` before comparing it with a step.
Below a step, a given quantity counts as missing. Use the share if given, otherwise the whole lot.
Each claim is the plan up to what earlier plans leave.

Every covering call brings a look, even a repeat. Keep a changed request even when it gets no more units now.
A cancel by id, a better trail price or a fill taking units from the lot also brings a look.
Skip the look for the lot's own exit fill if it is still that exit's working order, made with units.
What its group took since collection does not change this test.

In list order, remake the called exit and any exit that:

- is asleep;
- has an order standing beside the old record (rule 11);
- was made with units different from its claim; or
- has a trail that just lost or regained its claim.

Decide that before applying the book's limit.
Grant the claim up to P on the lot's side. Grant nothing if P is flat or on the other side.
An exit that falls asleep loses its orders and leaves its group. On waking it gets a new place if it gets units.

*Recorded on TradingView 2026-12-13.*

A later exit can take only what the earlier claim leaves, even when the earlier exit has no working price.
When the first claim covered the lot, the second exit took nothing.
When the first exit was reissued, the second took only the unclaimed part.
The comparison covered fills and the remaining position, not pending orders or Pine's internal value.

*Recorded on TradingView 2026-12-14.*

**11. An exit's two orders, and its record.** An exit has up to two orders, a limit and a stop.
The stop stands at the nearer of the fixed stop and the trail's stop. When one order fills, the other goes.
Each has its own units, queue place and record. Its first price with units gives it the entry name then in use, or none.

- a. After sleep or a change of group, make a fresh order at the back with the current name or none. Otherwise, when c calls for replacement, compare the new price and units with those still standing. A change sends the order to the back but keeps the original name. With neither change, keep its place and take the new comment. Making it without a price or units removes the name. A group cut alone does not.
- b. Each exit place remembers the last call's prices, comment and grant. On a direct call for the same exit, entry and group, check whether the last call's order still stands there. If all three terms match, keep that order in place with the units its group left it. Take the new request and review the lot as usual. A look without a direct call skips this first test.
- c. In all other cases compare each price, comment and grant with the order's record. A match leaves the order alone, even at zero units. On a miss apply a and update the record. When the group took all the units, the first order back stands beside the old record. At the next look apply b and c to that record.
- d. The stop's record uses its level. Start and offset matter only through that level. A moved stop updates its record. Sleep or a grant of nothing leaves no record. An unstarted trail has no stop price on record.
- e. A group cut to zero is not reversed by the lot's own cut while processing that very fill.

After a group cut, repeating the call kept the cut order ahead of a rival.
A neighbour's call restored the larger size behind the rival.
Changing the comment alone restored units and the fill carried the new text.
The same request with a smaller grant could replace the order.
A larger request with the same grant could take more later.

*Recorded on TradingView 2026-12-13.*

When every price on a repeat call evaluates to `na`, the exit has no level.
Remove its old bracket and keep its claim.
On both sides, the market crossed the old bracket without a fill.
The second exit also took nothing and the lot stayed open, ruling out a still-working bracket.
The claim is inferred from the second exit's failure to take any units.
The comparison covered fill ids, sides, sizes, prices, times, kinds and trade legs, not pending orders.

*Recorded on TradingView 2026-12-14.*

**12. Trails.**

- a. `profit`, `loss` and `trail_points` count from the price at which the exit's own lot was booked. When a call gives a price and a distance for the same thing, the one the price reaches first counts. If `trail_points × tick` overflows with a target, the distance counts as not given. For a start add `trail_points × tick` to the entry for a long, or subtract it for a short. For a finite level, put the start, stop or limit on the harder tick using the allowance in rule 1. A trail starts on the higher tick for a long and the lower tick for a short. For a finite stop or limit compare whole ticks to test reach. Keep the level as a count, even when the trade export and Pine give different last bits for its price.
- b. A trail starts when it looks at a price at its start or beyond; before that it has no stop. Keep the best price seen. Cut `trail_offset` down to whole ticks first. Place the stop that far behind the best price, on the harder tick. At a start pause all trails see the tick. At ordinary prints use the raw chart price. Compare it with the start tick times the tick size, including the last bit. A trail already at or beyond its start when called starts from the current tick.
- c. In a calculation every exit made anew looks at once. During a fill round a remade exit waits for the next joint look. At the open, either extreme or the close, a trail remade during the joint look may still look in that pass (rule 2c). At a start pause between those prices, skip a trail if it had already started and was remade in that pass (rule 2b). A trail that gets its claim back looks at once at the restoring fill's booked price, or here without a fill. A trail born with its lot starts from the booked tick including slippage. It does not look again in that round.
- d. An extreme is a print even at the opening price. Skip the trails' look just after a start pause if the raw extreme goes no farther than that start. The account still looks. An improvement of even the last bit over a best kept as ticks times tick size counts at a print, not at the exit's own call. An unchanged stop keeps its place. The exported price does not decide whether the best price improved.
- e. Look in the order the trails began. A change of start or a restored claim puts a trail last. A better price brings a look at the lot's exits.
- f. Forget the start and best on a change of start, cancellation or loss of the claim. A change of offset or size does not erase them. Trails still look while asleep or without units.

With the magnifier on, the last jump in rule 1 applies to trails too.
A stop passed on the jump filled at the chart close. A start passed on the jump could leave a zero-offset exit until the next session.

Reissuing a trail on every bar kept its peak when only the offset changed.
Changing the start reset the peak.
At equal distances from the open to the high and low, the low still came first. The recorded trail fills with and without smaller bars support the start and peak rules; they do not establish a common path through the bar.
At the end of the range a next-open order had no next open, so the trade was marked without a sale.
With orders on the close, the position closed before the run ended.

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

An overflowing trail start never starts.
The reading cannot tell that apart from a missing start.

*Recorded on TradingView 2026-12-14.*

## The fills

**13. A round of fills.** A waiting margin call joins the same round as a market order on its side.
Collect all market orders and reached stops with the units they have now.
Market orders come before stops. Among stops take the harder level first, then queue order.
The buys fill, one after the other, then the sells.
A market buy or a reached buy stop fills before a waiting margin sale at that point.
When a side runs out, collect what was made meanwhile. Add it at the end and take buys first again.
When none remain, fill one reached limit with its current units, buys first, then the harder level, then the queue.
Start again. On historical bars each working price ends a leg, so this priority never puts a later crossing ahead of an earlier one.
On a live leg the chart sees only the end, so orders take their turns there in this priority. The price paid still comes from the path.
A stop-limit arms at the leg's end: on a move from 100 to 105 a buy stop at 102 starts a bid at 103 that waits until the price comes back to 103.
Check a new lot's exit at the leg's end too: on a move from 100 to 95 a resting bid pays 98, but its new offer at 97 must wait because the price is already 95.

A script that calculates only at the close also has its live orders matched at each state of the chart.

At collection a stop-limit whose stop is reached becomes a limit at the back.
Its group does not notice. It can trade at this point or remain a limit on later bars.
A collected order keeps its units even if its lot disappears. Only its group can take it away.
An exit whose limit and stop are both reached trades as a stop.

Book market orders and stops at the point's price with adverse slippage in whole ticks.
A host can change slippage during a run, and each fill uses the value in force at that fill; turning off `calc_on_order_fills` stops calculations after fills, and turning it on resumes them only if the run began with it on.
The run keeps the `process_orders_on_close` and the `close_entries_rule` it began with.
Limits have no slippage. A limit needs n ticks beyond its level in every round, where n is `backtest_fill_limits_assumption`.
Compare the extreme with a finite trigger in whole ticks before choosing the booking price (rule 12a).
A touch that is not enough leaves no trace.
Exactly at the trigger, book the limit's own price. Farther past it, book the price here.
This choice affects the booked price only. The required distance still applies at the open.
At an open until its calculation and at the close after the closing calculation, always use the price here.
When the limit was made plays no part.

At the open, apply rule 12a to a fractional request, then require the declared n ticks beyond the limit (rule 13 (5)).
With one tick required, a fractional open that was also the low did not go far enough.
When the low later reached the required tick, the order filled.
With three ticks required, neither buys nor sells filled after only one or two ticks; both filled after three.
The comparison covered fills, absences and sizes, not prices for unfilled orders or waiting time on crossings.

*Recorded on TradingView 2026-12-14.*

A stop placed just after an entry follows the same rules. A gap through it fills at the open. A touch on the way fills at its level.
An earlier exit can reserve all the units until its claim is released (rules 10 and 11).
After a limit fills between pauses, the calculation waits for the next extreme.
If the new stop is already passed, it can fill there in the second round (rules 2 and 3).

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

An exit level that overflows is still a level.
Compare it in plain double arithmetic.
If the market is already on the side that triggers the order, the infinite level is reached at once.
If the market would have to cross that infinite level, it is never reached.
A stop already reached when placed fills at the next price, here the next open for both longs and shorts.
An explicit `na` supplies no level, so the machine places no order for that leg.
The lot stayed open.
The comparison covered fills and positions, not pending orders or Pine's internal value.

*Recorded on TradingView 2026-12-14.*

**14. Groups.** A group has a name and a kind, cancel or reduce.
The same name with the other kind is another group. Entries and plain orders can use either.
An exit's group always reduces. Market orders are in none.

The name finds the group while it has a member. An entry or plain order joins with its call.
An exit joins when it has both a working price and units. An unstarted trail alone holds no group.
A member leaves on fill, cancellation, replacement or the end of its lot.
An exit also leaves on sleep, loss of its units or removal as spent.
A collected entry or plain order cut to zero stays until its turn.

A fill acts on its own group. If that group has emptied, the fill acts on nobody.
A late fill can free the name even when a newer group has it. The newer group lives on with its members.

A member that fills acts on its group as follows:

- Cancel: every other member goes.
- Reduce: subtract the units actually filled from each price on the same side, down to zero. Take the other side to zero. A zeroed entry or plain order goes. A zeroed exit stays on its lot and leaves the group. Its claim and original entry names survive.
- Already collected: cancellation or an opposite-side reduction prevents the fill. A same-side reduction leaves the collected units intact.
- Members keeping units go to the back in the order of reduction. Recordings of the same script differ on that order.
- A reduced stop-limit waits for its stop again. It can reach it again at once.

A cancel group can also go on replacement (rule 5d) or refusal at the fill (rule 20).

A waiting exit did not yet belong to the group when the other exit filled.
The reversing entry included what the book still held.
In the breakout pair the opposite entry, sized while flat, could fill later on the same bar after the first exit.

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

**15. What a fill closes.** An exit closes its own lot first.
Under ANY a close takes the lot it belongs to first (rules 7 and 15). The displayed id does not select it.
A FIFO close takes lots of its id first. Then take the oldest lots.
Remove emptied lots and their exits before reviewing the exits of a partly cut lot.
Closing a whole lot ends the instructions naming its entry (rule 9).
When the position is flat or turns, instructions covering lots end. Waiting ones stay.
FIFO reports the oldest lots closed first. ANY lists the lots actually closed, in fill order.

For `strategy.exit`, take the first nonempty text from the filled leg's comment, the common comment and the exit id.
Use `comment_profit` for a limit, `comment_loss` for a stop and `comment_trailing` for a trail.
The leg decides, whatever the gain or loss. Omitted text, `na` and `""` fall through alike.
The fill, the trade and `strategy.closedtrades.exit_comment()` all show the same text.

*Recorded on TradingView 2026-12-13.*

**16. What a fill opens.** What is left of a fill opens a lot with the id of the order that fills, also for an exit or a close.
The book is set to the open lots. Give the new lot its exits one by one.
Take the calls naming its entry first, then the others. In both groups take closes first.
What is due at this price joins the round at once.
Under ANY, a margin call still covering the position gives the new lot its own market exit.
It joins the original sale in the same round and follows rule 13.

An exit stop reached as the lot opened joined the entry's round.
At a separate chart open the stop took that open with adverse slippage, even when the first smaller open differed.
A standing exit applied to a later addition too.
Each lot's target and stop distances counted from its own entry.

Keep the signed size q of each lot, even for a buy made negative by a wrapped cap.
The position is `Σq`. For a nonzero position use the entry average from rule 17.
At a zero sum the average was `na` and the open result zero, though lots were still open.

With a negative sum, a filled FIFO close added a positive lot without reducing the original lot or realising a gain or loss.
Neither leg of an exit filled even when both levels were reached.
A close of all lots at a zero sum left the offsetting lots intact.
At full margin, the account sized buys as for a short. Those buys also added lots.

Under FIFO, a named close of the lone negative lot, an explicit close for its full size and a close of all lots each bought the offsetting quantity.
The position became zero, but both lots stayed open.
When two such calls competed, only the first bought.
Under ANY the close placed no order for the negative lot (rule 7).

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

**A reversal has no rule of its own.** An entry against the held side adds the opposite units in the book to its request.
It trades as one signed transaction. It closes the held lots and opens the rest as a new lot under its own id.
The old side's exits end with their lots. No step asks whether an order is a reversal.

*Recorded on TradingView 2026-12-13.* *Derived, not measured: rules 4, 13, 15 and 16 suffice.*

## Money

**17. Equity.** Equity is the initial capital plus closed results and the open result at the price here, less commissions paid.
Under FIFO the account closes lots in the order shown by the list of trades.
A percentage fee uses the booked price. A fee per contract uses the units.
For an order of W units with fee F, each lot it closes or opens takes `r((units / W) × F)` independently.
When part of the new lot closes, it pays `r((part / opened units) × share)` using the lot's rounded opening share.

At a margin check, use the following calculation for longs and shorts. Let q be the quantity still held in each lot and p its entry price.
Use the held size from rule 18: `(k × h) × 1e-8` for k whole steps and `h = round(step × 1e8)`.
Start the sum at zero and add each `q × p` in fill order. Multiply and add separately in double arithmetic.
For a nonzero total quantity Q, divide once: `average = sum / Q`.
At price x the open value is `(x − average) × signed Q`. The signed quantity is positive for a long and negative for a short.
This calculation predicted the first margin order at every recorded tie; the comparison excludes runs where a missing entry prevented the tie. Summing separate lot profits missed some of those orders.
These readings did not test the calculation at an order's funds check (rule 19) or a risk limit (rule 22).

*Recorded on TradingView 2026-12-13; arithmetic confirmed against the recorded ties on 2026-12-14.*

Write `r(x)` for rounding to ten significant digits, half up, never coarser than a whole unit of money.
A side's rate is point value times its margin fraction.

**18. Sizing from money.** For a default size, use the price a straight move to the order would give.
A calculation after a fill supplies the price and equity for new calls. It does not resize an existing order.
For a market order use the price here. For a stop use the farther of here and its level.
Include adverse slippage in both. For a limit use the better of here and its level without slippage.
Form the price first: `(tick count × tick) × point value` gives the unit cost before fees.
Include signed slippage in the tick count where due.

Use the specified cash, including its fraction, or the percentage of equity at the call.
Cap the default percentage at 100% before fees only when both margins are zero.
This does not cap an explicit size, the resulting holding on an addition or the whole transaction on a turn.
With both margins positive, use the requested percentage. Do not cap it at the reciprocal of the margin fraction. Rules 19 and 20 decide whether it fits.

With one margin zero and the other positive, use the requested percentage on both sides (rule 18b).
Rule 19a accounts for entries that did not open and turns that only closed the old position.
No additional refusal at the fill is needed.
The comparison covered the default quotes and resulting positions, not the unfilled opening size or the reason for refusal.

*Recorded on TradingView 2026-12-14.*

Only a size based on a percentage of equity keeps back commission, according to the declared fee type (rule 18b).
Subtract a fee per order from the budget before rounding it. Add a fee per contract to the price.
For a positive percentage fee use `price × (1 + fee)` to ten significant digits.
For a zero fee keep the unrounded tick product. Omitting commission gave the zero-fee quote; this compared quoted sizes, not queue positions or fills at an unchanged open.

For a default size, round the budget once by rule 17. Divide by unit cost in double arithmetic.
Cut the quotient down by its decimal digits. A size exactly on a step stays there.
For a size given in the call, skip budget rounding. Cut the supplied decimal down to whole steps, never to the nearest.
The step is the case's own `syminfo.mincontract`. A quantity in one call replaces only that order's default.
It does not change the minimum. A missing field does not establish a step of one.
Without a declared step, cut the magnitude down to whole units of `1e-8` and restore the sign after multiplying the count by `1e-8`. A zero count places no order. A declared native grid checks an explicit size for admission instead of resizing it. A test for a fractional symbol must supply its actual minimum.

For k whole steps, let `h = round(step × 1e8)`. The size in units is `(k × h) × 1e-8`.
Form the first product once in double arithmetic.
For the recorded steps, h also equals `100000000 // round(1 / step)`, where `//` is integer division; no other steps were compared.
Keep the same size through the fill. At the sizing price, `strategy.default_entry_qty` quotes the new units alone, even on a turn.

For a stop sized as a percentage of equity, TradingView used the stop price with signed slippage and allowed for commission.
Omitting either cost changed the size.
When a stop-limit sized as a percentage of equity could fill across a gap, it kept the size set at the stop without slippage.
A jump beyond its limit armed it; a return could fill it.
This held for buys and sells.

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

**19. Funds at the call.** Mark equity E at the calculation's tick price, `count × tick` (rules 1 and 17). Use the current tick price for the cost tests. Do not reserve a new commission here.
Carry gains and losses at full precision. Printed equity can hide a difference of one bit.

For a market entry or plain order against a holding, use **one test at every equity**.
The call passes the margin check if either condition holds:

- **(i)** The ordinary test below admits it after any entry cut.
- **(ii)** Equity at the call is zero or negative and the order's own margin rate is zero. Place the full order without any money test, including the entry cut and the price test.

From flat, an entry with zero margin cost passes the funds check even at negative equity (rule 19). Except for that case and (ii), use the ordinary tests:

- For an entry, add its own units to the filled units on its side. If `r(units × price × rate) > E`, keep only enough to close the other side of the book. With nothing to close, rule 5a applies.
- For either order, take `abs(filled position + signed order units)`. Use the higher of the order's rate and the rate of the side left holding units. On a full turn only the incoming rate counts. Refuse if the rounded cost of the remainder exceeds E. Equality fits.
- Test the quote of rule 18 against `r(r(money / rate) / units)`. Equality passes. For an opening part, test only the units beyond the opposite filled position. Use the order's rate and E less the margin of filled units on its side. A stop-limit whose stop is already reached can be tested at the calling close.
- For a reduction, test the units left with E and the held side's rate. This is a separate price test. Use the price the order would get, including slippage for markets and stops. A limit has no slippage. When nothing remains the reduction passes this test without division.

Below zero equity, (i) always fails. With zero own margin, partial, exact and larger orders filled in both directions.
Reversals opened the requested lot as well as closing the old side. Clipping the entry would have lost that lot.

At zero equity either condition can admit the sale. A partial sale with a positive long rate and zero sell rate passed by (ii).
Reversing the rates made the partial sale fail both tests. An exact sale and an entry cut to the closing part passed by (i) at positive rates.
Both left nothing. Zero does not exceed zero.

The same test held for buys at zero equity. A partial cover passed at zero buy margin and failed at positive buy margin.
The exact cover and the entry clipped to a full cover both passed.

Above zero equity, (ii) is off. A zero-rate buy failed when equity could not carry the short left over.
Using only the order's rate would let that buy through. Using only the higher rate would block reductions that filled below zero.

Suppose H units are held long. One market sale of H + 1 turns the book short.
A second sale of one still reduces the filled long. Its price ceiling uses H − 1 at the long rate, after fees already paid.
The same ceiling goes to the open.

Closes and exits are never checked. Even below zero equity a named close can trade.
If a forced sale gets there first, the close can open a short.

Equity one double step below the rounded cost failed at the call, even if the next open was cheaper.
With the tick product equal to the written price, equal funding passed at the close or at an affordable next open.

A blind comparison confirmed this test in both directions, for entries and plain orders.
An earlier entry or close of all lots in the same calculation did not change which test applied.
The zero-equity covers were confirmed separately.

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

**20. Funds at the fill.** Outside rule 19(ii), test the price again at an open and for a stop wherever it fills.
Use the booked price, including slippage, with the money, rate and units from the call.
A market order is tested again only at an open. A limit reached inside the bar is not tested again.

An exact tie passes. A refusal fills nothing. The order goes, its cancel group with it.
The book keeps what the order played. The exits it put to sleep stay asleep.
If a turn fails, neither part fills. The old position stays whole.
Outside rule 19(ii), each plain order faces its own tests at the call and its own price test at an opening fill.

A market order that failed the price test at the next open left the old position intact.
From flat, a gap could likewise prevent a sized entry from opening.
When the opening price left enough money for only the smaller of two plain orders, only that order filled.
This held in either call order, on the same side and on opposite sides.
When the opening budget covered both, both filled.

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

**21. The margin call.** The account looks at each pause, at the closing looks of rule 3a and after each lot a fill closes, cuts or opens.
The look after a lot does not yet count that lot's new result and fee.
They count from the next look, even within the same fill.
Entry fees paid earlier stay paid.

The shortfall is `r(r(held units × price × rate) − equity)` at the held side's rate.
Do not round equity. Let k be the price in ticks. Use the position's margin rate as a fraction:

- `unit cost = ((k × tick) × point value) × margin rate`.
- A positive shortfall asks for `4 × floor(shortfall / unit cost / step)` steps. Floor first, then multiply.
- If the floor is zero, ask for one whole unit, not one step.

The recordings establish how to group the factors in the unit cost used as the divisor.
At an exact half, the grouping of the product for the rounded margin requirement is still open.

For the recorded shorts at full margin, a call came only when equity at the high fell below the rounded requirement.
Equality gave no call. Use the unrounded equity from the account, not its printed value.

A fresh shortfall counts the request anew. Recovery alone leaves a waiting call intact.
Make the order at a pause's look, or at its turn if the shortfall was found after a lot.
Only then limit it to what is held, give it a number and put all exits to sleep.
Making it resets the book. Under FIFO the call is one order.
Under ANY it is a close of its size on every lot, sent by the account, and works like any other close:

- Each lot gets a market exit for the call's own size, or for all it holds. They are made in name order. Each claims its units ahead of the priced exits, which are made anew with the rest.
- The exits wait for the call's turn. A market order that takes a lot's units in the book puts the exit there to sleep, so it misses that turn.
- A later call on the lot, or a cancel by id, makes the exit anew. It goes behind the orders already queued but keeps its claim ahead of a younger close.
- Once the turn has come, an exit that is awake trades in the next round, like an immediate close. It keeps the name of its call.
- The instruction stays on the cover list, so a new lot gets its own exit (rule 16). It ends when the position goes flat or turns.

Trade in queue order in the next second round. At the chart close use rule 3a.
If there was no second round, the call joins the first round at the next open.
A competing buy goes before a margin sale, just as in any other round.
Keep the units counted at that pause, even after recovery. The FIFO price test still applies.

At the next smaller open and in the second round at a high, the buy traded before the waiting margin sale.
This held for market buys and reached stops under both close rules, even after recovery.
Under ANY the exits also took the new lot at the same price.
Under FIFO that lot stayed open.
Above the FIFO ceiling only the buy filled at the open.

Under FIFO the equity of the sending look must carry what remains:
`r(r(equity / rate) / units left) ≥ price`, including slippage.
Failure removes the call and leaves exits asleep. A new shortfall can send a larger call.
Under ANY there is no such test.

Fees alone left a shortfall that called for one whole unit.
Without the fees the earlier fills still occurred, but the margin calls disappeared.
The order budget used the conversion rate at the call.
A margin check used the rate at the look.
At a conversion rate of one with orders on the close, the recorded margin exits traded on the bar after entry, with calculation after fills both off and on.
A waiting FIFO call within its ceiling traded at the next open with adverse slippage.
One that failed was dropped.

A call for one unit waited at the close while the closing calculation closed one lot at once.
Under ANY with lots of one unit, the call sold every lot, the closed one last, and the close had nothing left. The age and the name of the closed lot made no difference.
With lots of two or three, the call sold one unit of the other lot and the close sold the rest of its own.
The next closing calculation closed everything. The first call then sold its unit of the closed lot at that close, though nothing was missing, and the close of everything traded at the next open.
Under FIFO the call sold the older lot, and the close then sold the younger.
Under ANY a buy that reversed a short closed all of it, and the call made before that buy did not trade.
Larger calls also took their own size from each lot, all of a smaller one, in name order and not by age.

*In short: the call sells its own size from each lot, all of a smaller lot, in map-slot order; the lot an immediate close names goes last; a buy that turns the position first leaves the call nothing.*

Once collected, the call keeps its side and units. Excess can open the other side.
Under FIFO, exits on lots it cuts are made anew and can trade in that round. Others wait for a look.
A cancel by id leaves the call. A cancel of everything removes it at once.
A later shortfall gives a new place behind intervening orders.

Number calls from `Margin call 0`, including calls that never trade.
All fills of a call share its id and the comment `Margin call`.
A sale sized before a margin cut can still sell the whole original size and leave a short.

In the margin revival recordings a turn put a short lot's exit to sleep. The following close got no units.
A gap refused both legs of the turn without waking the exit. A later margin call cut the lot.
Left alone, the exit bought the rest at the call price. Cancelling or replacing it left a short to mark.
Only the replacement bought the rest on a later crossing.

At half margin without fees, `strategy.margin_liquidation_price` rounded down for longs and up for shorts.
At full margin it gave `na` for longs and a price for shorts. Near full margin even negative prices were possible.
The paid entry fee counted. No second fee was reserved.

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

**22. Risk limits.** Check whether trading is blocked where a script order would be made.
A limit that's reached withdraws nothing: waiting orders stay, trade later and may open a position that no rule closes again.
Calls made after it don't trade, for the rest of the run or, with the daily limits, of the day.
A daily block ends with the next day's first bar. Drawdown and consecutive losing days block trading for the run.

Drop new entries and plain orders during the block.
A dropped entry also removes an older order of its id. A dropped plain order leaves it working.
Keep close and exit instructions, but make no order, even for a lot opened by a waiting entry.
A repeated waiting exit sets the terms for a new lot on the next day. A trail still starts and improves.
When trading resumes, do not recreate missed orders. Wait for a new call, a new covered lot or a trail starting or moving its stop.

Each limit closes the position in its own way:

- **Drawdown.** Test at a pause if units have closed since the last look. Include open profit and all fees. Take the place of a waiting or simultaneous margin call. Set the close size once, using the units held at the look that detects the breach (rule 22). The order trades in the second round here, at the next extreme after a fill on the way, or at the next open after a closing fill.
- **Consecutive losing days.** Compare end equity, including open profit, with the previous day's end. A finite non-losing day resets the count. Allow entries while the count is below the limit. Make a market order at the end of the last losing day for the units then held. It trades in the next opening round by its ordinary place. Keep its size even if earlier orders intervened.
- **Daily filled orders.** Count each filled order once. Send the close at the threshold fill. It trades where a margin call found at that fill would trade, for everything held then. Other market orders at the open trade before its second round.
- **Daily loss.** Set the day's base to equity after the session's opening fills, including any carried close; do not test those fills.
  Use the account's look (rule 21a) after every lot closed, cut or opened, even the last lot out.
  Earlier lots of the same fill count; this lot's result and commission count from the next look.
  At a halt, check after orders trade unless the price repeats the last fill's tick.
  When the loss from the base reaches or exceeds the limit, close everything after the halt's fills in place of a margin call (rules 21c and 21d).
  A close sent on the way trades at the next halt; one sent after the closing calculation trades at the next open before limits, even in a new session.
  If nothing is held at its turn, the close expires without a trade; new calls stay blocked for the day, but waiting orders can fill and this limit will not close what they open.
  Live, a close sent at one print trades with the next (rule 21f).

A loss to negative infinity counted as a losing day.
A later undefined change did not add a loss or trigger the daily cash limit.

For drawdown or daily loss set in cash and percent together, both limits stand. The first reached closes.
Set the same limit twice in one unit and the tighter value stands in either order.
For consecutive losing days (rule 22), a limit of zero stops the run with `RE10001`. Zero gives no report. A literal `-1` fails to compile with `CE10039`.
With `int(na)` the count comparison fails from the first day. With one, the first losing day trades in full.
For daily cash or percentage loss and cash drawdown, `na` means no limit.
Positive infinity imposed no limit in those settings or in the losing-day count.

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

**23. What the calculation sees.** A calculation sees the fills so far, including their effect on the position and account.
Use the price here for sizing. After fills, the chart bar and volume are already final, even at the open.
Pine restores `var` to the end of the preceding bar and keeps `varip`.

When an entry and a margin sale traded at the same open, the first calculation after fills saw the whole entry.
The margin sale and a new market order then traded there.
The next calculation saw both fills.

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

**24. Calculation on every history tick.** With `calc_on_every_history_tick`, calculate at every open, extreme and close whether anything traded or not.
Calculation after fills adds nothing to this schedule. The chart shows the open, the extremes so far and this price as the close.
In both historical schedules `barstate.isconfirmed` and `barstate.isnew` are true.

Historical requests give the closing calculation's values throughout the chart bar.
On a higher timeframe, lookahead off switches to the finishing period on its last chart bar. Lookahead on gives its final value throughout.
On a lower timeframe the choices give the last and first smaller bars respectively.
`request.security_lower_tf` gives the whole array in order.
In a gap on another symbol, gaps on gave `na` and gaps off kept the preceding value.

*Recorded on TradingView 2026-12-13.*

## The report

**25. Where the report begins and ends.** Begin at the start of the range TradingView returns, even if the export starts later.
Use TradingView's `returnedRange.from`. Pine counts the first admitted bar as zero. Earlier calls never run. No order from them waits at the first open.
With orders on the close off, a market entry called at the first admitted close fills at the next open.
If the list shown starts later, earlier entries can be left off that list.
Their effect on the position, money and table of names remains.

On historical bars every fill carries the chart bar's opening time, with or without the magnifier.
Pine reports that same time for entries and exits. The smaller bars decide the walk, not the timestamp.
On the same bar keep trades in the order they settled on the walk. Do not sort them again by their labels.
Name order creates the exit orders for held lots. The queue then orders the fills, and FIFO or ANY assigns each closed part.
Read the report by trade number, exit row then entry row. The order of group reductions can change which lots close. It does not permit a shuffle of the report.

At the end of the recorded history, the report marked open lots at the chart close.
That held even when the last smaller close differed.
The full report can include a marked open trade even if a closed-trades export omits it.
A mark is not an exit fill.

Maximum equity run-up is an account measure, separate from a trade's run-up.
As soon as equity reaches or exceeds the old peak, reset the trough to the old peak before scoring the rise.
An exact return earns nothing for the recovery from the old trough.
A move above the peak earns only the excess.
Pine's `strategy.max_runup` and the report agreed on maximum equity run-up; this comparison did not test individual trades' run-ups.

*Recorded on TradingView 2026-12-13 and 2026-12-14.*

## Open points

Three live limit questions remain open under rule 13. The walk starts
at the preceding calculation, visits new extremes farther first, and
ends at the current price. Only a fresh limit can take the first jump.

- **OPEN — equal distances.** Compare a cancelling buy and sell with
  both ends newly extended by equal distances from the preceding price.
  The surviving fill identifies which side came first. Compare its
  price with its level and the extreme. A one-tick difference is not a tie.
- **OPEN — new bar.** With calculation on every tick, compare consecutive
  calculations across a boundary with a ranged first read inside the
  old bounds. For a buy the new low, close, level and opening must be
  strictly increasing in that order. Mirror the reading for a sale.
  A single opening print or two close-only reads cannot settle this.
- **OPEN — distance measure.** Record both bounds extending when the
  nearer end has grown more. A fresh limit strictly inside that extension
  distinguishes a continuous fill at its level from a jump to that end.

The prices for trailing stops and percentage fees are settled on the grids tested (rules 12b, 13 and 17). These questions remain:

- Whether a refused close gives a working neighbour another look. Keep the ordinary looks until a fill distinguishes the two outcomes.
- One comparison of the first different fill depends on a low that neither trace records. The walk explains the other first differences; this comparison did not cover the rest of each run.
- After a constrained grant, compare a changed request and an unchanged one with the same prices, comment and grant. Look for a later difference in size or priority that would distinguish the two repeat tests.
- The full report replay needs each case's minimum contract. Checks using recorded quantities cannot verify all fills or refusals.
- The historical calculations in rules 23 and 24 do not establish what happens on live ticks.
- With negative equity and a zero margin rate, check whether the account issues a margin call.
- Rule 17's open profit formula, `(x − average) × signed Q`, is recorded for margin calls only. Rule 17 also applies that formula to the funds check in rule 19.
- How TradingView groups the factors when rounding the margin requirement at an exact half remains open.

The price comparisons gave these results:

- For a trailing stop, subtract `offset × tick` from the raw best price for a long. Add it for a short. Use double arithmetic, then round outward to a tick (rule 12b). For fills without a gap, Pine reads `count × tick` and the export shows `count / pricescale` (rules 1 and 13).
- Pine uses `count × tick` for gross profit and loss. Percentage fees use the export price, `count / pricescale` (rule 17).
- Pine supplies one band with the declared tick (rule 1).

## Known differences from TradingView

If results differ, use the rule in the last column. Each row gives the expected behaviour.

| Decision | Outstanding difference | Rule |
|---|---|---|
| Trails | Find the start from the booked entry price and the full `trail_points × tick` distance. Then round the start level. | 12a |
| Trails | Fix: with a target, treat an overflowing `trail_points × tick` as an omitted distance. | 12a |
| Exits | On a direct repeat, check the last call's terms before the order record. | 11b, 11c |
| Exits | On each lot cancel only the first matching exit. | 8 |
| Exits | Remove spent ids before dividing the lot at each look. | 10 |
| Exits | Keep the working price's original entry name. If that leg closes its own lot and leaves none of that name, end the unnamed cover of the same exit id. | 9, 11a |
| Exits | Fix: take the magnitude of a negative exit quantity before checking the size. | 10 |
| Exits | Fix: if no matching lot or waiting order exists, drop the call before checking its arguments. | 9 |
| Exits | For `strategy.close("")`, report `Close position order` as the exit id. | 5 |
| Margin and forced closes | When making a margin order, put all exits to sleep and reset the book. Finding a shortfall alone does neither. | 21c |
| Margin and forced closes | Under ANY play each lot's market exit into the book. | 7, 21c |
| Margin and forced closes | Test the FIFO price against the ceiling from the sending look, even in an extra round at a trail start. | 2b, 21e |
| Margin and forced closes | For the divisor, multiply the tick price by the point value, then by the margin rate. | 21b |
| Margin and forced closes | A daily-loss close replaces a waiting or simultaneous margin call. It survives a cancel of everything. | 8, 22 |
| Margin and forced closes | Under ANY give a new lot its own market exit while the margin call still covers it. | 16, 21 |
| Orders from calculations | Fix: refuse a change of side under a pending id with `RE10028`. | 5d |
| Orders from calculations | For a market entry or plain order against a holding, skip the funds tests if equity is nonpositive and the order's own margin rate is zero. A partial reduction qualifies. | 19(ii) |
| Orders from calculations | Cut the quantity down to whole steps using the actual minimum contract. | 18 |
| Orders from calculations | For both quoted and held units, convert k steps with `(k × h) × 1e-8`, where `h = round(step × 1e8)`. | 18 |
| Orders from calculations | Use the same budget and commission calculation for the default quote and the order at the sizing price. | 18b |
| Orders from calculations | Read the low 64 bits of the step count as a signed integer, even for a large position cap. | 4 |
| Orders from calculations | Limit the projected entry position to `1e12` units or the translated cap, whichever is smaller. | 4 |
| Orders from calculations | Check a calculated size when making the order. A size of exactly `1e12` units passes. | 4 |
| Orders from calculations | For a plain order, `qty = +∞` requests the default with or without a cancel group. | 4 |
| Orders from calculations | At the exact trigger, book the limit price. At an open before its calculation or a close after its calculation, use that point's price. | 13 |
| Orders from calculations | With only the minimum move and tick, use `minmove / tick` for the scale. | 1, 12a |
| Orders from calculations | Repeat the price test for a market order or limit only at an open. | 19(ii), 20 |
| Risk limits | During a trading stop keep the terms of closes and exits without making new orders. | 22 |
| Risk limits | A zero limit on consecutive losing days stops the run with `RE10001`. | 22 |
| Risk limits | With `int(na)` as the losing-day limit, the count comparison fails from the first day. | 22 |
| Risk limits | Compare each day's end equity, including open profit, with the previous day's end equity. | 22 |
| Risk limits | For drawdown and daily loss, keep the tighter limit in each unit regardless of call order. | 22 |
| Risk limits | Set the daily-loss base after the first opening round, including any forced sale due from yesterday. | 22 |
| Risk limits | Test daily loss at the account's look after each lot and at halts off the last fill's tick. | 22 |
| Risk limits | Count each filled order once. | 22 |
| Risk limits | A zero position cap stops the run with `RE10001`. | 4, 22 |
| Risk limits | Positive infinity leaves daily cash loss, daily percentage loss and cash drawdown unlimited. | 22 |

An opening print is booked on the tick grid before slippage. *Derived, not measured: apply the same booking rule at an interpolated opening print.*

## Special places

- **Price scale:** the declared move and scale give one tick for the run; when the scale cannot be recovered, the host still estimates it from the tick.
- **Quantity:** a symbol step belongs to its call, and only the case declares `mincontract`.
- **Sizing:** a percentage of equity reserves the applicable percentage, order or unit fee.
- **Ticket shares:** a lot keeps its rounded opening share and original size as the basis for every cut.
- **Exit ids:** a spent id belongs to a lot, so another lot can still use it.
- **Exit sizes:** the adapter takes the magnitude before cutting the request to whole steps.
- **Close names:** the written position identifies the call, while the target supplies the displayed name.
- **Margin:** an exact half in the requirement can still leave a one-unit difference.
