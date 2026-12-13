# The order machine

This document describes how the engine handles a strategy's orders, from the call to the fill. The reference is TradingView: each rule below was read from recordings made on TradingView, unless it is marked "Derived, not measured".

All of it is one state machine in the engine's kernel. The machine does not depend on any strategy or on any language. The Pine side only turns each Pine call into one of the machine's events (see "The Pine mapping"); no Pine word, and no pattern of Pine calls, shapes the machine. It is kept small on purpose: each state and each mark below is there because of a TradingView reading that a machine without it cannot explain, and the tables name that reading.

## States

The machine has **6 states**: three kinds of things, with two states each.

| # | State | Why it exists | Reading |
|---|---|---|---|
| 1 | An order works. | A working order waits with its prices and its place in the queue (rules 8 and 16). | Every recording. |
| 2 | A stop-limit order's stop has been reached. | The order goes on working as a limit after the price has left the stop again, on later bars too, so the price alone cannot tell it from a stop-limit that still waits for its stop (rule 16). | As rule 16: recorded on TradingView 2026-12-11 and 2026-12-12. |
| 3 | An exit works. | An exit (what one exit id has on one lot) has its orders, a limit and a stop, in the queue (rule 14). | Every recording with an exit. |
| 4 | An exit is asleep. | A close or a market order that takes its lot's units in the book stops the exit without ending it: the exit keeps its claim and comes back, as a new order at the back of the queue, at the next look at its lot (rules 9, 10 and 13). Ending the exit and leaving its orders working both disagree with the recordings. | As rules 9 and 13: recorded on TradingView 2026-12-12 and 2026-12-13. |
| 5 | A standing exit instruction covers lots. | The instruction that one exit call leaves gives its exits to the lots it covers and to every lot of its id that opens later (rule 12). | Every recording with an exit call. |
| 6 | A standing exit instruction waits. | An instruction given with no open lot of its id waits for an entry or order of that id, so the new lot gets its exit. One that covered lots ends when the position is flat or turns, so the next holding does not inherit an old exit (rules 12 and 18). | As rule 18: recorded on TradingView 2026-12-12; the waiting itself as rule 12: recorded on TradingView 2026-12-12 and 2026-12-13. |

## Marks

Beside its states the machine keeps **5 marks** in use; mark 3 is removed. A mark changes what a rule does without being a state of its own.

| # | Mark | Why it exists | Reading |
|---|---|---|---|
| 1 | A trail has started, or not yet. | Before its start a trail has no stop; once started, its stop follows the best price it has seen (rule 15). | As rule 15: recorded on TradingView 2026-12-13. |
| 2 | A trail's start pause: still waiting, or had. | Each start gives one pause of its own, the first time the price stands there (rule 4b). Whether it has had it is noted for the trail's place in its call, not for the trail: when a trail's order goes, the younger trails of that call with the same start move up one place each and find there what is noted. | As rule 4: recorded on TradingView 2026-12-13. |
| 3 | A trail born with its lot has not yet had a better price than the one the lot was booked at. | Removed: a recording contradicts it (rule 15d). | As rule 15d: recorded on TradingView 2026-12-13. |
| 4 | An exit id has finished with a lot. | An exit id that has taken units from a lot gets nothing from that lot any more, also after a cancel (rule 12). | As rule 12: recorded on TradingView 2026-12-12 and 2026-12-13. |
| 5 | A margin call waits. | It keeps its units and its side until its turn, and trades even when the position has gone; a cancel of an id never removes it, and a cancel of everything takes it away at once (rule 23). | Recorded on TradingView 2026-12-12 and 2026-12-13. |
| 6 | Something has traded since the last calculation. | With calculation after fills, the script calculates at a pause only if something has filled since its last calculation (rule 5). | Recorded on TradingView 2026-12-13. |

Mark 6 is cleared at the close of every bar.

The machine also writes one more flag: whether the orders of the last price still wait for their round. It is written but read by nothing, so it is not counted as a mark, and a coming change removes the writes. Derived, not measured.

## What the machine keeps between prices

- The open lots, each with its id, its signed units, the units it opened with, the price its distances count from, its exits, and the exit ids that have finished with it.
- The working orders, each with its place in the queue.
- The book: the lots as they would be if the market orders of this calculation had filled already.
- The standing exit instructions.
- Every id, in the order in which it first came in, and the size of the table of names (rule 12). The order of names is built from them: the order a table of 16 places gives is computed outside the machine and handed in, and the machine splits it further at each growth of the table.
- The groups, by name and kind.
- The last queue number, the last price, and the number of margin calls made so far.
- For the walk through a bar: where the round before the last calculation ended, mark 6, and the unread flag.

The money side keeps values (the equity, the closed results, the commission paid), not states. The risk limits keep no state in the machine: beside it they keep values (the day's base, and whether trading is stopped), refuse calls before they reach it, and can ask it to close the position (rule 24).

## The Pine mapping

The machine knows these events: an entry (units, side, prices, group, and how many lots its side may hold), an order, a close of a set of lots, an exit for a set of lots, a refusal of an id, a cancel of an id, a cancel of everything, and an account close. For the walk through a bar it knows a jump to an open, a move to a price, the close of the bar and the script's calculation. The Pine side turns each Pine call into these events. Ids such as `Close position order` are plain names to the machine.

| Pine | Event |
|---|---|
| `strategy.entry` | An entry. Its units are fixed at the call; a cash or percent size is turned into units there. `pyramiding` is the number of lots its side may hold; `strategy.risk.max_position_size` and `strategy.risk.allow_entry_in` cut its units (rule 7). |
| `strategy.order` | An order. An infinite size, unless the order's group is a cancel group: a refusal of its id, which ends its older order. |
| `strategy.close` | Under FIFO, a close of the lots of its id, named `Close entry(s) order strategy.close_<k>`; under ANY, an exit at market for the lots of its id, or nothing when no lot of the id is open (rule 10). With `immediately = true` it trades at this point. |
| `strategy.close_all` | The same for every lot, named `Close position order`. |
| `strategy.exit` | An exit for the lots of `from_entry`, or for all lots without it, with its plan (`qty` or `qty_percent`), its prices and its distances in ticks (rules 12 to 15). With no lot, no order and no standing exit at all: nothing. |
| `strategy.cancel`, `strategy.cancel_all` | A cancel of the id; a cancel of everything (rule 11). |
| `strategy.risk` limits | While a limit stops trading, a `strategy.entry` call becomes a refusal of its id and every other order call becomes nothing (rule 24, and "Known differences from TradingView"). The drawdown limit closes the position with an account close; the limit on losing days with an order for the units held; the two daily limits with a close of every lot (rule 24, and "Known differences from TradingView"). |
| `strategy()` settings | `calc_on_order_fills`, `calc_on_every_history_tick` and `process_orders_on_close`: when the script calculates (rules 5 and 6). `close_entries_rule`: which lots a close takes first. `slippage` and `backtest_fill_limits_assumption`: whole ticks (rule 16). `initial_capital`, `margin_long`, `margin_short` and the commission: the money side (rules 21 to 23). The bar magnifier: the path through the bar (rule 3). |

## Rules

These rules say how an order behaves in this engine, from a strategy's call to its fill. They are TradingView's behaviour, read from recordings made on TradingView, and the engine's order machine follows them as written here. Where a recorded rule is not in the engine yet, the section "Known differences from TradingView" says so; questions no recording answers yet are listed by name under "Open points". Each rule ends with its source: "Recorded on TradingView" with the date of the recordings, or "Derived, not measured".

## Words

- A **point** is one price the machine looks at. A **pause** is a point where the trails and the account look too: the open, both extremes, the close, and the first time the price reaches a trail's start.
- A **round** is one pass of fills at a point (rule 16).
- A **lot** is what one fill opened and still holds. The **book** is the lots as they would be if the market orders called in this calculation had filled already; **P** is the book's signed size and **N** its number of lots.
- An **exit** is what one `strategy.exit` id has on one lot. It **works** or is **asleep**; asleep, it has no order. Its **claim** is the number of units it may take from its lot; its **units** are what it would trade now, which can be fewer.
- The **queue**: every price of every order has a place in it. "Goes to the back" means it gets a new place behind all others.
- **FIFO** and **ANY** are the two values of `close_entries_rule`.

## The way through a bar

**1. The path.** A bar is walked from its open over the nearer extreme and the other extreme to its close. The low comes first when open - low <= high - open, compared in plain double arithmetic with the chart's own prices. Between two of these four prices the path passes every price of a working order and every trail's start, in the order in which the price meets them; the next one is looked up again after each. An open that gaps past a price does not visit it.
*Recorded on TradingView 2026-12-13.*

**2. Prices on ticks.** The tick is one number for the whole history: the symbol's minimum tick as it is today, also where the exchange has a table of ticks by price (the engine refuses such a run yet: see "Known differences from TradingView"); the orders need no such table. Every price the orders use is counted in whole ticks of it, the fills too, and so are all distances given in ticks (`profit`, `loss`, `trail_points`, `trail_offset`, the slippage and the required ticks for limits). A level that is asked for (a limit, a stop, a price given as a distance from the lot's price, or a trail's start) goes to the tick the price must reach to trigger it, which is the tick farther from the market; but a level that lies no more than 0.01 / pricescale² (in price) past a tick stands on that tick, also exactly at that edge. The test compares the distance past the tick with that band; it does not round the level first. The band is the same for the limit and the stop of `strategy.entry` and of `strategy.exit`, for a trail's start, and for the levels of `strategy.order`. On a chart whose tick has no short decimal form, only a last-bit difference counts as lying on the tick (see "Known differences from TradingView"). The open, the high, the low and the close stand on their nearest tick, and exactly half way goes up: floor(price / tick + 0.5), counted with a division in double arithmetic. A market order, and a level the open has already passed, take the open on that tick. Only two things see the chart's own price between ticks: which extreme comes first (rule 1) and a trail's best price (rule 15).
*Recorded on TradingView 2026-12-12 and 2026-12-13; one tick for the whole history, also where the exchange has a table of ticks, and the band around a tick, 2026-12-13; for the levels of `strategy.order`, a level exactly at the edge of the band, and charts whose price scale is above 100000, derived, not measured.*

**3. With smaller bars (the bar magnifier).** The chart bar is walked as its smaller bars, one after the other, each from its own open over its own nearer extreme and other extreme to its close. Between two smaller bars the price jumps, and a smaller bar's open is an open like the chart bar's. When the chart bar's own open differs from the first smaller bar's open, the chart open is a point of its own first. When the last smaller bar's close differs from the chart bar's close, the path visits that smaller close and then jumps to the chart close.
*Recorded on TradingView 2026-12-13.*

**4. A pause.** At a pause:
- a. a round of fills with everything this price has reached (rule 16);
- b. if a trail that is still waiting at its start stands here for the first time since it was made, this price is a pause of its own, whatever follows. Each start has one such pause. An open that jumps over a start does not use it up. Whether a start has had its pause is noted for the trail's place in its call, not for the trail: one `strategy.exit` call that covers several lots has a trail on each, and those with the same start stand in a row, the oldest first. When a trail's order goes, because it filled, its lot is gone or its exit has no claim any more, the younger ones move up one place each and find there what is noted. Only a pause of the path counts, never the price a lot was booked at (see "Known differences from TradingView");
- c. all trails look (rule 15): their stops move, nothing trades;
- d. the account looks (rule 23); a margin call it sends puts every exit to sleep;
- e. the script calculates, if a calculation is due (rule 5);
- f. a second round: the waiting margin call, what the script ordered here, and the stops the trails moved. It comes when the walk moves on from this price, or at the close as rule 6 says.

If b found a start, a second round comes at once, and a to d run again before the script calculates; the same after f, as long as another trail stands at its start here for the first time. A trail made at this price exactly at its start gets both rounds but no calculation. At every other price on the way there is only a round of fills; a margin call that such a fill brings waits for the second round of a later pause. At an open, the waiting margin call trades in the first round, with the other orders; a margin call found between two batches of fills at an open trades in the second round at that same open.
*Recorded on TradingView 2026-12-13.*

**5. When the script calculates.** The script always calculates at the close of the bar. With calculation after fills (`calc_on_order_fills`) it also calculates at the open, the first extreme and the second extreme, once at each, if something has filled since its last calculation, a margin call included: at most four calculations in a bar. A calculation sees every fill since the last one, the fills on the way included; fills after the second extreme share the closing calculation, and what trades after the closing calculation brings none. What the script orders at the open or at an extreme trades at that same price in the second round, if the price has reached it. With smaller bars the script can calculate after fills at each smaller bar's open and extremes, and at the close of every smaller bar but the last, if something has filled since its last calculation; what it orders at a smaller bar's close, or at a separate chart open, trades in the first round of the next open, at that open's price, and a margin call found there trades at that open before everything else, with the units counted where it was found, also if the money is enough again by then.
*Recorded on TradingView 2026-12-13.*

**6. The close of the bar.** After the closing calculation a waiting margin call trades first and alone; the exits it makes anew wait for a later round. Then every close called with `immediately = true` trades. Then the account looks, then all trails look. With orders on the close (`process_orders_on_close`) a second round follows at this price, and the trails look once more; otherwise the orders wait for the next open, a margin call that the account sends only now included.
*Recorded on TradingView 2026-12-13.*

## The calls

**7. Units of an entry or a plain order.** An order's own size is fixed at its call and cut down to whole quantity steps. `strategy.entry` trades its own size q plus |P| when P is on the other side. On P's own side it gets nothing once N has reached the `pyramiding` limit; the limit is asked at the call only, never at the fill. `strategy.order` trades its own size, with no limit. The money check (rule 21) may cut the units or refuse them before the limit is asked. `strategy.risk.max_position_size` and `strategy.risk.allow_entry_in` cut an entry's own units at the call. A size given by money (`default_qty_type` cash or percent of equity) is made at the call; a limit that is already marketable then is sized at the market price, without slippage. For a size in percent of equity, a commission per order is taken off the money before the money is rounded to ten significant digits; with a positive commission in percent the price is price × (1 + commission), also to ten digits (see "Known differences from TradingView"). With zero commission the price is the unrounded product ticks × tick size in double arithmetic. At margin 0 a default size in percent of equity is at most 100 % of the equity at the call: above 100 % it is the size for 100 %, and the commission, the price and the cut down to whole steps work under that cap as for any other size in percent of equity. With both margin rates above 0 there is no size cap: the requested percent counts, subject to rules 21 and 22.

At a quantity step of 0.0001, entries, plain orders, closes and exits on either side use the decimal digits to cut the size down to whole steps (rule 18c of version 5). Neither flooring the binary value nor rounding to the nearest step gives that cut: 0.3, 4.1 and 1.001 stay as written, and 0.30008 becomes 0.3.
*Recorded on TradingView 2026-12-05 and 2026-12-12; the size of a limit already marketable at its call, the commission in a size given by money, and the cap at margin 0, 2026-12-13. For the cap and its absence above margin 0, ADD3-d point 1 (TA2 read-offs readoff-b4-1213.md and readoff-b4-pm-1213.md); for zero commission, ADD3-d point 7 (TA2 read-off readoff-b4-pm-1213-b.md); for the decimal cut, ADD3-d point 9 (TA2 read-off readoff-b7-1213-c.md).*

**8. One id, one order.** Each id has at most one working order, whichever function calls it. A `strategy.close` call has the id `Close entry(s) order strategy.close_<k>`, where k numbers the close calls from 0 (this engine counts them in the order in which their lines are first called); every `strategy.close_all` has the id `Close position order`. Each call is judged like a new one:
- a. **No units:** nothing is placed, and the older order of the id is gone. A refusal by the money alone leaves the older order in place if function, kind, group and group name are the same.
- b. **The same order as the one that stands** (function, group, prices and units): it stays as it is and keeps its place, whichever bar it was called on. A stop-limit whose stop was reached stays a limit. At market the group name must equal the previous call's too, although a market order is in no group; under another name it is a new order at the back of the queue.
- c. **At market again in the same calculation, by the same function, under the same group name or none both times:** the call only corrects the order. The `pyramiding` limit is not asked. Into the book goes only the difference, new units less old, as a buy if it is positive and a sell if it is negative, whatever the order's side. With other units the order goes to the back of the queue. A close still closes the lots of its first call's id first.
- d. **Anything else** is a new order with its full units at the back of the queue, and the older one is gone. When the older order was in a cancel group, the group's other members go with it, unless the new order has units and the same function, kind and group.

*Recorded on TradingView 2026-12-12 and 2026-12-13.*

**9. Into the book.** A market call trades into the book at once, as if it had filled: the oldest lots first (a close takes the lots of its id first; under ANY a close takes its own lot first), and what is left opens a lot there. The exits of every lot that loses units in the book fall asleep. What an older order played stays in the book when that order goes. A priced order is never played, even if the price has passed it. The book is set back to the open lots at the start of every calculation, after a cancel that withdrew an order or an exit call (rule 11), and when a margin call is sent.
*Recorded on TradingView 2026-12-12.*

**10. Closes.** A close's scope is the open lots of its id; for `strategy.close_all`, every lot. All exits of the scope's lots fall asleep, also when the close then does nothing. Only lots that are really open count. A `qty` below one step counts as no `qty`: the close takes its `qty_percent` if it gives one, otherwise everything in its scope; a `qty` of exactly one step counts as given.
- **FIFO:** one order. Its units are the smallest of the wish (a percent counts from what the scope's lots still hold together, and is at least one step), the scope's units, and what P still shows on the open side. Without units, or with fewer lots in the book than in the scope, the call does nothing and an older close of its id stays. The close takes its units first, also against older exits.
- **ANY:** `strategy.close(id)` is a `strategy.exit` at market with `from_entry = id`, and `strategy.close_all` is the one with no id; rules 12 to 14 hold for it, and it has one market order per lot. With no open lot in its scope at the call it is nothing; it does not wait for a lot. Called for a held lot it enters that lot's list of exits before the exits with prices and behind older closes, so it takes its whole share before them. It is played into the book when it is called, woken or born, its own lot first; when its units change while it works, only the difference is played. A close with a quantity takes that quantity from every lot of its id.
- **`immediately = true`:** at the close of the bar it trades right after the calculation (rule 6). In a calculation after fills it is a market order like any other.

With a `qty` above 1e12 the script stops with `RE10024` only when an exit's order is made for a held lot. This applies to `strategy.exit` under both FIFO and ANY, and to `strategy.close` under ANY. With nothing held, no order is made and the script goes on. A FIFO `strategy.close` has no such check: it closes what its scope holds and the script goes on. At exactly 1e12 both the exit and the close take what is held.

*Recorded on TradingView 2026-12-12 (FIFO) and 2026-12-13 (ANY, `immediately`, and a `qty` below one step). For sizes at and above 1e12, ADD3-d point 9 (TA2 read-off readoff-b7-1213-c.md).*

**11. Cancels.** `strategy.cancel(id)` removes what carries the id: the working order, the exit call, and every exit the call has made, also one that an ended call left behind. Every order has an id, a close included (rule 8); the id of an entry does not reach the close of that entry. When a removed order is in a cancel group, every member of the group goes too. Then the exits of all lots are looked at (rule 13), with the P the cancel found, also when it found nothing. Then the book is set to the open lots, but only if an order, or an exit call that still covers or waits for lots, went. `strategy.cancel_all` removes every working order of the script, every exit call and every exit, and always sets the book to the open lots; it also takes a waiting margin call away at once, which `strategy.cancel` never does (rule 23). A close sent by `strategy.risk.max_drawdown` or `strategy.risk.max_intraday_loss` still trades after `strategy.cancel_all` in the same calculation (see "Known differences from TradingView").
*Recorded on TradingView 2026-12-12 and 2026-12-13; for the two risk limits, ADD3-d point 4 (TA2 read-off readoff-tie-1213-b.md, F3).*

## The exits

**12. What an exit covers.** A `strategy.exit` covers the open lots of its `from_entry` (with none, every lot) and every lot of that id that opens later, until the position is flat or turns. With no open lot of that id it waits for a working entry or plain order of that id; if there is none, the call is nothing. The same exit id with the same `from_entry` keeps its place among the calls. A call that names an entry ends as soon as any order has closed a lot of that id whole; its exits on other lots stay. An exit id that has taken units from a lot gets nothing from that lot any more, also after a cancel. An exit whose prices are all `na` is a call like any other: it replaces the older call of its id, takes its claim and its place, and never trades.

When no id is named, lots are gone through id by id in the **name order**. Each id has a place in a table of names: h = 31 × h + (the character's code) over 32 bits, and the place is (h xor (h >> 16)) modulo the table's size; the table has 16 places and grows at the next look-up after it holds too many names, more than three quarters of its places, also when that look-up finds its id there already: to 32 places after the 13th id, to 64 after the 25th, and further after that. A lot's opening looks its id up, and so do a `strategy.exit` that names the id and is not nothing and a `strategy.close` of an id with open lots. The lowest place comes first; of two ids in one place, the one that came in later comes first; within an id, the oldest lot comes first. An id comes into the table with its first lot, or earlier with the first `strategy.exit` that names it as `from_entry` and is not nothing. A fill that only closes brings no id in, nor does a waiting order or an exit without `from_entry`, and no id leaves the table during the run. A lot that an exit or a close opens carries that order's own id; one that a margin call opens carries the margin call's id (rule 23).

*Recorded on TradingView 2026-12-12 and 2026-12-13; the name order, 2026-12-13; which calls look an id up, derived, not measured.*

**13. Units of an exit, and the look at a lot's exits.** A new exit goes to the end of its lot's list. Its plan is the whole lot, a share or a number of units; its claim is the plan, at most what the plans before it in the list leave of the lot. A share goes down to whole steps but is at least one step, max(1, floor(units × share)), counted from the units the lot opened with, also after others have taken part of it. A `qty` below one step counts as no `qty`: the plan is then the share that `qty_percent` gives, or the whole lot without one; a `qty` of exactly one step counts as given.

The exits of a lot are looked at by a `strategy.exit` that covers the lot, by every `strategy.cancel`, by a better price of one of its trails, and by every fill that takes units from the lot, except the fill of one of the lot's own exits while it is still that exit's working order, made with units. At a look these are made anew, in the order of the list: the one that was called; every one that is asleep; every one whose order stands beside its record (rule 14); every one made with other units than its claim, unless those are just what P allows now; and every one whose trail had no claim and has one again. Each gets its claim, but at most P on its lot's side: nothing when P is flat or on the other side. From then on it works. An exit that falls asleep has no order and leaves its group; made anew, it is another order.

*Recorded on TradingView 2026-12-12 and 2026-12-13.*

**14. An exit's two orders, and its record.** An exit has up to two orders, a limit and a stop; the stop stands at the nearer of the fixed stop and the trail's stop. Each has its own units and its own place, and when one fills, the other goes. When the exit is made anew, each order gets the exit's units:
- a. If the exit was asleep or its group is another one, if this price has moved, or if the standing order has other units, it is a new order at the back of the queue. Otherwise the order keeps its place and takes only the new comment.
- b. On record stands what each order was last made with: its comment, its price and its units. For the stop the price is its level; a trail's start and offset count only through the level they give, so an exit called again with only another start or offset keeps its stop order, its units and its place while the level stays. When the script calls the exit with exactly what is on record, the standing order is not touched: it keeps its place, its comment and the units its group lowered it to, also zero. What counts is what the exit gets, not what the call asks for.
- c. The first order after the exit's group took all its units stands beside the old record. The next look at the lot, whatever causes it, puts the new terms on record; a call back to the old terms before that leaves the new order as it is.
- d. Nothing is on record for an exit that is asleep or gets nothing, nor the price of a trail that has not started. A stop that its trail moved is on record where it stands now.
- e. What a fill's group took to zero, the cut of the lot by that same fill does not bring back, while that one fill is being worked on.

*Recorded on TradingView 2026-12-13.*

**15. Trails.**
- a. `profit`, `loss` and `trail_points` count from the price at which the exit's own lot was booked. When a call gives a price and a distance for the same thing, the one the price reaches first counts.
- b. A trail starts when it looks at a price at its start or beyond; before that it has no stop. From then on it keeps the best price it has looked at, and its stop lies the offset behind that, on the tick farther from the market; a `trail_offset` with a part of a tick is first cut down to whole ticks, while `profit`, `loss` and `trail_points` stay as in a. The best price is the chart's own price, with its part of a tick, at the open, the extremes and the close. At the pause its start has (rule 4b) the tick counts, and when the chart's own price there lies short of the start, the first best price is the start. When the price stands at the start or beyond as the call comes, the trail is under way in the same step, from that price as a tick, and does not look again in that call.
- c. In a calculation every exit made anew (by its own call, a cancel or another call) looks at once. In a round of fills, and while all trails look, an exit made anew does not look; it waits for the next look of all trails. All trails look at every pause, and at the close once more after the calls. An extreme is a print for the trails also at the very price the path is at already, as when the bar opened there. Only right after the path stopped at it for a trail's start, with the chart's own price no farther along than that start (its tick times the tick size, last bit included), is it no print: no trail looks there; the account does, and a calculation that is due comes. A trail looks also when its exit is asleep or has no units. A trail born with its lot starts from the price the lot was booked at, slippage included, as a tick; it does not look in the round of that fill, and is like any other trail from then on, also for the last bit of rule 15d.
- d. A better price works like the exit called again (rules 13 and 14), also for the lot's other exits. An equal price is not better, with one exception: the best price is kept as ticks × tick size in double arithmetic, and a chart price beyond that number by its last bit counts as better when all trails look, but not at the exit's own call. Such a price does not move the stop, so the stop keeps its place.
- e. Trails look in the order in which they began: by their calls, and on a new lot in the order in which it gets its exits. A trail goes to the end of that order when its start changes or when its exit gets a claim again.
- f. A trail is forgotten, its start and its best price, when its start changes (the price or the distance, as numbers in the call), when its exit is cancelled, and when its exit has no claim on the lot at a look. Another offset or size does not make it forget, nor does sleep, nor do other fills.

*Recorded on TradingView 2026-12-13.*

## The fills

**16. A round of fills.** A round collects all market orders and all stops that are reached, each with the units it has now: market orders before stops, among stops the one that is harder to reach first, then the queue. The buys fill, one after the other, then the sells. Each time a side has nothing left, the round collects again what was made meanwhile; it goes to the end, and the buys come first again. When nothing is left, ONE limit that is reached fills (buys first, then the one that is harder to reach, then the queue) with the units it has now, and everything starts again.

A stop-limit whose stop is reached becomes a limit at the back of the queue, each time the round collects; its group does not notice, and it can fill at this same point. Once its stop was reached it stays a limit, also on later bars. A collected order trades what it was collected with, even if its lot has gone meanwhile; only its group can take it away. An exit whose limit and stop are both reached trades as a stop.

Prices: market orders and stops are booked at the point's price plus the slippage, against the order, on the tick. A limit is booked at its own price when the point is exactly its trigger on a move along the bar; at an open, and in the rounds that follow a calculation or the closing calls, it is booked at the point's price. Limits have no slippage.

Required ticks (`backtest_fill_limits_assumption` = n): a limit is reached only when the price is n ticks beyond it, at every point, the open too, and its trigger is its price moved by those ticks. A touch that is not enough leaves no trace.

*Recorded on TradingView 2026-12-11 and 2026-12-12; the limit's price at its exact trigger, 2026-12-13.*

**17. Groups (`oca_name`).** A group has a name and a kind, cancel or reduce; the same name with the other kind is another group. It lives while it has a member, and its name finds it only that long: the next order that asks for the name then founds a new group. Entries and plain orders can be in either kind; an exit's group always reduces; market orders are in none. A member is an order that stands: not an exit that is asleep, nor one whose only price is a trail that has not started; an exit without units stays a member. An entry or plain order joins with its call, an exit when it is made; a member leaves with its fill, a cancel, a replacement or the end of its lot, and an exit also when it falls asleep. A fill acts on the group its own order was in, whoever has the name now; an order collected earlier may fill when its group is empty, and then it acts on nobody.

When a member fills, with n the units that really trade:
- cancel: every other member goes;
- reduce: a member on the same side loses n units on each of its prices, down to zero, and a member on the other side goes to zero; an entry or plain order at zero is gone, an exit at zero stays with its lot;
- already collected: an order that the group cancels, or one on the other side, does not fill any more; one on the same side still trades what it was collected with;
- members that keep units go to the back of the queue in the order in which they were lowered, the exits of the lot whose own exit just filled last;
- a stop-limit lowered after its stop was reached waits for its stop again.

*Recorded on TradingView 2026-12-12.*

**18. What a fill closes.** An exit closes its own lot first; a close under FIFO closes the lots of its id first; then, like every order, the oldest lots. The lots a fill empties are taken away with their exits, and then the exits of the lot it cut are looked at (rule 13). When a fill leaves no lot of an id, the calls that name that id end; when the position is flat or has turned, every call that covers lots ends, and a waiting one stays. Under FIFO the list of trades shows the oldest lots as closed first all the same; under ANY it shows the lots that were closed.

When a `strategy.exit` fills, the closed trade's exit text is the first non-empty string in this order: the filled leg's own comment (`comment_profit` for the limit, `comment_loss` for the stop, `comment_trailing` for the trail), the call's common `comment`, then the exit id. An omitted argument, `na` and `""` all fall through alike. The other legs' comments are ignored.
*Recorded on TradingView 2026-12-12; for the exit text, 2026-12-13 (TA2 read-off readoff-cmt-1213.md).*

**19. What a fill opens.** What is left of a fill opens a lot with the id of the order that fills, also for an exit or a close. The book is set to the open lots. The new lot gets its exits one after the other: the calls that name its id first, then the others, and in both groups the closes first. What of them is due at this price joins the round at once.
*Recorded on TradingView 2026-12-13.*

**20. A reversal has no rule of its own.** An entry against the held side is sized by rule 7 (its own size plus the units P holds on the other side) and trades by rule 16 as one signed transaction, which closes the held lots and opens the rest as one new lot under its own id (rules 18 and 19); the old side's exits end with their lots. No step asks whether an order is a reversal.
*Derived, not measured: it follows from rules 7, 16, 18 and 19.*

## Money

**21. Funds at the call.** With margin set, an entry or plain order is checked at its call, at the price the script stands at (on the tick), against the equity there: the closed results plus the open lots marked at that price, less the commissions already paid. Its margin is units × price × point value × the margin rate of its side, rounded to ten significant digits before it is compared; equal fits. For the test of the resulting position the rate is the dearer of the order's rate and the rate of the side that stays (rule 19b of version 5). On a full turn the side that stays is the incoming side, so only its rate counts.
- An entry whose own units, added to what is held on its side, do not fit keeps only the units that close the other side; with nothing to close it has no units (rule 8a).
- An order whose resulting position, counted from the open lots, does not fit is refused, and nothing is placed.
- The part that opens gets a price cap: the highest price at which the free equity (the equity less the margin of what is held on the order's side) still buys its units, with ten-digit rounding. When its quote at the call (its limit, its stop, or the price here when it is already marketable; a stop-limit by its limit; with the slippage for market orders and stops) is above that cap, it is refused.
- An order that only reduces the position passes a price test at its call and at its fill: the equity must carry what the order leaves, at the price it would trade at, slippage included, at the margin rate of the position's side. At the call a market order, or a stop already passed, counts at the price there plus the slippage; a stop farther away at its level plus the slippage; a limit at its own price, or at the price there if it is already passed, never with slippage. At the fill it counts at the fill price; a limit reached inside a bar is not tested again. Refused, it places no order at the call, or it is gone at the fill; the position stays whole.
- Closes and exits are never checked.

*Recorded on TradingView 2026-12-11, 2026-12-12 and 2026-12-13; for the rate on a full turn, ADD3-d point 1 (TA2 read-off readoff-b4-pm-1213.md); for equality in both the entry and the resulting position tests, ADD3-d point 4 (TA2 read-off readoff-tie-1213-b.md, F1).*

**22. Funds at the fill.** The cap set at the call goes with the order. At an open, in the rounds that do not belong to a move along the bar, and for a stop at any point, an order whose fill price is above its cap does not trade: it is gone, it spends nothing, and what it played into the book stays. A limit filled on a move along the bar is not checked again.
*Recorded on TradingView 2026-12-11 and 2026-12-13.*

**23. The margin call.** With margin set, the account compares the margin the position needs at a price, rounded to ten significant digits, with the equity, which is not rounded and counts every commission paid before. It does this after every lot that a fill closes, cuts or opens, not once per fill, and at every look (each pause, and at the close after the immediate closes). In the comparison right after a lot, that lot's result and its closing commission, or an opening lot's own commission, are not counted yet; they count from the next comparison on. What an earlier lot of the same fill has booked counts already in the comparison after the next lot, and a closing lot's share of its entry commission was paid before, so it stays paid there. A shortfall above zero brings a margin call of four times the shortfall's units (shortfall / (price × margin rate), floored to the quantity step), or of one whole unit when that floor is zero, never more than is held.
- A look that finds a shortfall sends the call anew, at the back of the queue, with its side from the position then, and puts every exit to sleep. A look that finds no shortfall keeps the waiting call in its place, cut to what is held and on the side of the position then; a look that finds nothing held removes it. A call that a fill sends waits.
- The call trades as a market order with the slippage: in the next second round (rule 4f), in the first round at an open, and first and alone at the close (rule 6). At its turn it trades the units and the side it has, even if a fill since the last look reduced, closed or turned the position; it then opens the other side.
- `strategy.cancel` of an id leaves a waiting call alone. `strategy.cancel_all` takes it away at once: no round trades it any more, neither the second round of the same point nor the next open. The account's next look that finds money missing sends a new call, with its own size and its own place in the queue, behind the orders the script has sent after `strategy.cancel_all`.
- Under FIFO it is one order that closes the oldest lots first, with a price cap that the account sets each time it sends or keeps the call; where fills are checked (rule 22), a call past its cap does not trade and is gone. Under ANY it is one order per lot, in the name order (rule 12), with no cap.
- Its id is `Margin call <n>`, the number without leading zeros, the first one `Margin call 0`. Every call of the run counts, also one that never trades, and all fills of one call carry its number. The comment of its fills is `Margin call`, with no number. A lot that a margin call opens carries its id.

*Recorded on TradingView 2026-12-11, 2026-12-12 and 2026-12-13.*

**24. Risk limits.** A limit that is reached leaves the script's waiting orders working: they trade later and may open a position that no rule closes again. From then on trading stops, for the rest of the run, or with a daily limit until the next day's first bar, and while it stops no order is made:
- A `strategy.entry` or `strategy.order` call is dropped. A dropped `strategy.entry` call also removes the waiting order of its id; a dropped `strategy.order` call leaves it working.
- A `strategy.close`, `strategy.close_all` or `strategy.exit` call is kept like any other, but it makes no order, neither for a lot that is held nor for one that a waiting order opens meanwhile (see "Known differences from TradingView").
- A trail goes on seeing prices: it starts, and its best price moves.
- When trading goes on again, nothing is made up for. An order comes only where one is always made: by a new call, for a new lot that the old call covers, or when a trail starts or its stop moves. So a `strategy.close_all` called on a stopped day closes the next day's new entry right behind its fill, and the old lot beside it stays.

How each limit closes what is held (see "Known differences from TradingView"):
- `strategy.risk.max_drawdown` is tested at the account's looks, with the open result and every commission, if a fill has closed units since the last look. Its close takes the place of a margin call, whether the call was waiting or was found at the same look. Only the close trades: in the second round of that pause; after a fill on the way, at the next extreme; after a fill at the close, at the next open. It takes everything held at its turn; with no lot left by then it does nothing.
- `strategy.risk.max_cons_loss_days`: a day loses when the equity at its end, the open result included, is below that of the day before; a day that does not sets the count back. The close is an ordinary market order, made at the end of the last losing day for exactly the units held then, and never cut. It trades in the first round of the next day's open, with the place of any market order there, so an order against the position that trades before it lets it turn the position; lots that come in at that open stay. With nothing held then, no order is made.
- `strategy.risk.max_intraday_filled_orders`: every filled order counts once. The close is sent at the fill that reaches the number and trades where a margin call found at that fill would: after a fill at an open, in the second round of that open, so the open's other market orders trade first and it trades behind them at the same price; after a fill inside a bar, at the next extreme, or at the bar's close when no extreme is left; after a fill at a bar's close, at the next bar's open. It takes what is held then, the units of the orders that traded before it included.
- `strategy.risk.max_intraday_loss`: the day's base is the equity at the open of the day's first bar, with everything paid so far, also the opening commissions of lots that are still held; a limit in percent is a percentage of it, for the whole day. The account looks at every pause of the path while something is held, the pause at a trail's start included (rule 4), and at every lot a fill closes or opens, also between two fills at one price; a pause at the price of the pause before it gives no look. A look sees what the day has booked so far, and the open result of what is held with the commissions already paid for it; the look at a closing does not see its result yet, the look at an opening not its commission (as in rule 23). When the loss has reached the limit, everything held closes at the pause where the path stands, behind the orders reached there; so if a fill between two pauses has booked it, that is the next pause, and the orders before it still trade. As with drawdown, the close replaces a waiting margin call or one found at the same look, even without `strategy.cancel_all`. A recovery afterwards undoes nothing. With nothing held there is no look: a loss that the position's own last closing completes is found at the next lot that opens, and that lot closes at once, at its own opening price. Afterwards trading stops for the rest of the day. With orders on the close, if a fill at the close completes the day's loss, the close trades at the next bar's open, not at that close, even if the price has moved in the position's favour. The next session trades as usual.

*Recorded on TradingView 2026-12-13; for the two closes beside a margin call, ADD3-d point 6 (TA2 read-off readoff-tie-1213-b.md, F2 and F4); for the loss completed at the close, ADD3-d point 8 (TA2 read-off readoff-tie-1213-b.md, F5).*

## Open points

- One exit id used both with and without `from_entry`.
- A default size in percent of equity above 100 % when one side has margin 0 and the other has margin above 0 (ADD3-d point 1).
- A waiting margin call beside `strategy.risk.max_cons_loss_days` or `strategy.risk.max_intraday_filled_orders` (ADD3-d point 6).
- With orders on the close off, how the day's base for `strategy.risk.max_intraday_loss` and the first round at the open fit together (ADD3-d point 8, TA2 read-off readoff-tie-1213-b.md, F5).

## Known differences from TradingView

- When a trail's order goes, the engine does not move the younger trails of its call up one place. It keeps a start's pause for each trail, as waiting, used by the price or used by a fill, and a fill uses it up only for the trails of the same call and start that got their place in the current round (src/order_machine.cpp, Machine::fill).
- Where the open's tick is exactly the start of a trail whose start has not had its stop yet, the trail reads that tick; the engine reads the chart's own price there, unless the trail is only now starting and the chart's price lies short of its start.
- The table of names turns a place with eight names into a tree; the engine keeps every place as a plain list (src/order_machine.cpp, Machine::ranked).
- The book is set back to the open lots when a margin call's order is made, at a look or at its turn; the engine does it when the call is sent, also in the middle of a round, and not at its turn.
- With required ticks for limits, a limit exactly that many ticks past it in the round right after a calculation inside a bar is booked at its own price; the engine books it at the price there.
- The number in a `strategy.close` id counts the close lines in the order of the script's text; the engine counts them in the order in which they are first called.
- A symbol whose exchange has a table of ticks by price runs with the one tick of today; the engine refuses such a run.
- On a chart whose tick has no short decimal form, only a last-bit difference counts as lying on the tick; the engine takes a level that lies no more than 10⁻⁹ past a tick, in price, as lying on it, which is more than a last bit at most prices (src/source/order_link.cpp, tick_slack).
- While a risk limit stops trading, a `strategy.close`, `strategy.close_all` or `strategy.exit` call is kept like any other and only makes no order, and with a daily limit it works from the next day on, for lots that open then; the engine drops these calls (src/source/order_link_calls.cpp, OrderLink::close, OrderLink::close_all and OrderLink::exit), so they make no order later either.
- While a risk limit stops trading, no order is made at all; the engine still makes the orders of an exit called before that time when a waiting order opens its lot then.
- On TradingView the close sent by `strategy.risk.max_drawdown` or `strategy.risk.max_intraday_loss` still trades after `strategy.cancel_all` in the same calculation (rule 11). In the engine `Machine::cancel_all` (src/order_machine.cpp:771) removes the close and `Risk::passed` (include/orders/risk.hpp:79) sends it only once.
- `strategy.risk.max_cons_loss_days` judges a day by the equity at its end; the engine compares the equity at the open of each day's first bar with that at the open of the day before.
- For `strategy.risk.max_intraday_filled_orders` the engine sends its close at its next look, a pause or the close of the bar, as an ordinary close of every lot (rule 10), which trades in the second round there, or at once at the close of the bar.
- For `strategy.risk.max_intraday_loss` the engine looks at the loss only at the pauses and at the close of the bar, never at a fill, so the look at the next lot's fill and the close of a new lot at its own opening price are missing; it closes with an ordinary close of every lot (rule 10), which trades in the second round there, or at once at the close of the bar.
- For `strategy.risk.max_intraday_loss` the engine leaves out the commission of every lot opened at the current point until the path leaves that point (src/source/order_link.cpp, OrderLink::Run::passed and OrderLink::Run::book_fill); TradingView leaves out only the last lot's commission and result in each look, so an earlier lot of the same fill counts at the next lot's look.
- The engine does not count the fills of the risk limits' own closes toward `strategy.risk.max_intraday_filled_orders` (include/orders/risk.hpp, Risk::filled and Risk::risk_close).
- For a size in percent of equity with a commission per order, the engine rounds the money to ten significant digits before it takes the commission off (include/orders/sizes.hpp, own_units).

## Input defaults, not order rules

- A symbol that declares no quantity step: no grid, no cut (the plain quotient). The link's 0.0001 for such feeds (census L3) is an input default of ours and stays an open row until the feed gives every symbol's `mincontract`.
- A run given only chart bars walks each chart bar by rule 1 (RULES.md, lines 33 to 43), with no sampler; between two points the way is continuous, so a stop crossed there fills at its level. If RECUT2's pair (lane lb-sp9-cx) shows a worse case, the sampler stays as a named input default.

## Checks a strategy cannot reach

The engine also checks a few things that no strategy can break. When one fails, the run stops with an error, because the fault lies in the engine or in a caller outside Pine, not in the strategy.

- A close made by a risk limit always carries the limit that made it, so its comment can name that limit.
- At the end of every bar, the position the strategy reports equals the units the machine holds.
- The list of trades never closes a trade the account still holds.
- Every fill falls inside the bar being walked.
- When a fill is applied, the machine's open entries and the strategy's open entries are equal in number.
- A close never has units left over once the open entries it may take are used up.
- The ticks a limit must be passed by are a whole number and never below zero; a negative setting counts as zero.
- Slippage is never below zero. TradingView does not compile a script whose slippage lies outside 0 to 1000000, so this check guards only callers that do not come from Pine.
