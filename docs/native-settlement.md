# Native resolved execution settlement {#native_settlement}

Settlement books what an order trades. The order machine supplies the opening
and the cuts of existing lots. The native consumer and the source order link
each stage those effects with the fill's time, interval and account rate.
Settlement books them once.

A program trades through its orders: send the order (`submit`), or
`execute_current` at the present price. No other call books an execution.

A host class can also ask what an execution would do to the present book:
`inspect_native_settlement` answers with the units and the fee, and
`project_native_settlement_v1` with the account as well. These
protected methods of `NativeStrategyHost` place no order and change no account.
They take an `execution::Action` and an `execution::Fill` from
`<pineforge/execution.hpp>`. The values describe immediate effects:

| Action | Effect |
| --- | --- |
| `Flatten{}` | Close every physical lot. |
| `order_action::Reduce{units}` | Close up to a finite, nonnegative quantity in FIFO order; never open or reverse. |
| `order_action::Transact{signed_units}` | Buy positive units or sell negative units; reduce opposite exposure first, then open any remainder. |

`Fill` carries the resolved finite price, order ID, comment, incarnation and
an optional total commission in account currency. Zero and negative prices
are representable; the caller decides which prices its instrument permits.
Settlement does not apply another tick rounding, slippage, lot step,
pyramiding cap or affordability decision.

The machine that holds the run's lots answers these questions, and it picks the
same lots as for an order. The answer is the order's: a question counts its size
in the unit that the book would take for this order, and leaves the book as it is.
`Transact{0.123456789}` opens `0.12345678`. A size that no unit counts, such as one
below `0.00000001`, is `UnrepresentableQuantity`, but a close takes what is held,
however much it names. Before the first run nothing is held: a buy is quoted, and
a close has no effect.

## How a fill is booked

1. **The size.** The order machine counts what the order trades: the units that
   it names, or those worked out at its turn, less what its group has taken.
2. **The lots.** The machine says how much of it closes what is held and how
   much opens. A size that the book can't count is refused here, before
   anything moves.
3. **The program.** `validate_execution_precommit` sees this as a preview and
   can refuse the fill.
4. **The trade.** The machine asks the run's limits and the money. An order that
   they refuse ends there and moves nothing. Any other takes its units off the
   lots of its scope, the oldest first, and the account books each cut: its entry
   price, both fees and what the balance gets.
5. **The rows.** Settlement writes down the account's numbers. Each lot that the
   fill took units of gives one closed trade with these units. The units left
   stay in their lot, and what the fill opens is a new lot.
6. **The journal.** The request journal writes down the fill
   (`ExecutionAppliedEvent`), then what follows from it for the order's group and
   for the exits that waited for it.

## Physical lots and quantities

FIFO allocation retains surviving lot identities, entry prices, paid costs
and proportional excursions. The surviving physical quantities determine the
resulting position and weighted entry price. For example, reducing lots
`{0.1, 0.2}` by `0.1` leaves the `0.2` lot as it was.

The order machine counts in whole units of `0.00000001`, in a signed 64-bit
integer ([order machine](order-machine.md)). That is room for about 92.2 billion
units. An order that needs more makes the unit larger, with a declared grid as
without one (`docs/pages/native-engine.md`, "What a host gets from a quantity").
Without a declared grid an explicit size is cut down to whole units of
`0.00000001` on submission and replacement. A size within four last bits of a
whole count is that count, and so is one within the quantity tolerance of its
nearest count. A larger unit cuts no explicit size: one between two units is
refused at the call. So are a size below one unit and an opening that no unit has
room for. A request also keeps the size as asked for, with a declared grid as
without one.

An order closes a lot whole when less than one unit, or at most the quantity
tolerance, would stay of that lot, by the counts or by the sizes as asked for
(`docs/pages/native-engine.md`, "What a host gets from a quantity"). Otherwise it
ends inside the lot, at a whole unit or at the next one above. So a program that
closes by the sizes it sent, by their sum or by the position it reads is flat.
After open 1.5, `Reduce` 1.3 and open 2.9 the book is `{0.2, 2.9}`, and `Reduce`
0.2 closes the first lot whole and leaves the second alone. `Flatten` closes every
lot. It compares no quantity and is never refused for one.

A quantity that can't be booked on the lots it meets is the request's refusal,
not the run's failure: a terminal `MatchRejectedEvent` with
`MatchRejectReason::UnrepresentableQuantity` (C:
`PF_NATIVE_MATCH_REJECT_UNREPRESENTABLE_QUANTITY`, the `reason` of a
`PF_NATIVE_EVENT_MATCH_REJECTED` row). Nothing moves, no fee is charged and the
run goes on. The host submits again if it still wants the trade. It is the answer
to:

- a size that the host first names at the match, if it is below one unit, lies
  between two larger units or is an opening beyond the count;
- an order that would lift the position past the count;
- on a quantity grid, a close between two steps that doesn't end with a lot any
  more (below).

The counts alone decide. A buy of `0.00000001` beside a lot of 200 million units
trades and is a lot of its own, although a `double` that large can't show it: the
position reads as before.

`inspect_current_execution` shows such a refusal beforehand, as a
`settlement_readiness` or, for a size that the host names, as a `terms_rejection`
of `UnrepresentableQuantity`. Only the second look of a quantity grid (below) is
made at the fill alone. A close at a flat book ends with a `NoEffectEvent`. Any
other answer, such as `InvalidBook` or `InvalidAccounting`, means a broken book,
price or account and stops the run with `SettlementFailure`.

### On a quantity grid

With `NativeRunSpec::quantity_grid` a size that lies between two steps is refused
at the call (`OffGrid`). A lot can still end up between two steps: a `HostSized`
close that is answered with `ExecutionGridPolicy::ExplicitUnits` takes any part of
its scope. So that such a lot can be closed:

- A `Reduce` of what is held now can end with any lot of its scope: with the
  oldest, with the second, and so on up to the whole scope. It closes whole lots.
  What is left of it at its turn has to end with a lot of that moment, be whole
  steps, or be all that is held or more. Anything else would split a lot between
  two steps and is refused as above.
- A `ScopeFraction` that comes to all that its scope holds takes it as it stands,
  unless its group has taken some of it. Any other share is cut down to whole
  steps.
- A `HostSized` close can be answered with all that its scope holds, unless its
  group has taken some of it.

A number nearer to the end of a lot, or to all that is held, than one unit of
`0.00000001` names it. A `Transact` and a `ReverseTo` have to be whole steps,
because they open.

### In a group

A fill of another order in the group doesn't stop the run either. In a group whose
effect is `GroupEffect::Reduce` each fill takes its units off every other member.
With `order_rules.group_ends_other_side` it takes them off the members on its own
side and ends those on the other. The cut is
counted in whole units as the book counts: 0.3 less 0.27 leaves 0.03. A member
whose size comes at its turn keeps the cut until then. When less than one unit is
left, the member ends. A cut doesn't look at the quantity grid.
`docs/pages/native-engine.md`, "What a host gets from a quantity", says what the
events show.

## Quantity tolerance

A run that declares `NativeRunSpec::quantity_tolerance = t` (C: the
`quantity_tolerance` tail of `pf_native_run_spec_ext_v1` under
`PF_NATIVE_SPEC_EXT_QUANTITY_TOLERANCE`; finite and positive, else
`NotFinitePositive` on `QuantityTolerance`) makes two quantities within `t` of
each other one quantity to the settlement. It is opt-in and absent by default,
and the spec digest folds the value only when it is present. It works with a
declared grid as without one. Under it:

- A close that comes within `t` of a boundary, the end of one of its scope's lots,
  ends at that boundary. A lot that would keep at most `t` closes whole. Where the
  request goes at most `t` past the end of a lot, the next lot isn't touched. Only
  if that lot is itself at most `t` does it close whole as well, so no dust stays
  behind the boundary. A request exactly at a boundary ends there, as without a
  tolerance. The scope's end is a boundary too: a `Reduce` or a crossing
  `Transact` at most `t` past the book closes the book and opens nothing.
- The start of a lot is no boundary.

For example, with `t` = 0.25 a `Reduce` of 9.75 or 10.25 closes the first of the
lots `{10, 3}` and leaves the second alone. Of `{10, 0.25}` a `Reduce` of 10.125
closes both lots, and one of 10 closes the first alone. A `Reduce` of 0.2 closes 0.2
of a lot of 2.9.

The fill reports the size asked for: `closed_units` and `filled_working` are the
request's units. Its rows add up to the boundary, at most `t` away, and its fee is
for the units that it trades. A host picks `t` well below its smallest quantity.

A script's book doesn't use the tolerance. It counts whole quantity steps of its
symbol or, where the symbol declares none, the units of a program's book, so a
close leaves no smaller rest (ADR-0001, "Kernel capabilities the Pine adapter does
not declare").

## Reversal to an exact exposure

To reverse a position, submit a `native_order::Request` with intent
`native_order::ReverseTo{signed_units}` through `NativeStrategyHost::submit`.
For execution at the current point, pass the accepted handle to
`execute_current`. The order machine closes the opposite book and opens the
admitted target. Positive targets open long; negative targets open short.
Use `Transact` instead when the signed quantity specifies the entire flow.

`execution::ReverseTo` describes the resolved target. A C++ adapter can
quote it without placing an order or changing the account:

| Method | Result and context |
| --- | --- |
| `inspect_native_reversal_v1(reversal, fill)` | Non-mutating `SettlementInspection` of physical effects and the current ticket. |
| `project_native_reversal_v1(reversal, fill)` | Non-mutating `AccountEffectProjection`, including account effects and the next cycle without consuming it. |
| `inspect_native_reversal_at(reversal, fill, fx)` | The same inspection at the supplied account-currency rate. |

For example, reversing a held long position of `1` unit to a short target of
`0.1` opens exactly `-0.1`. The target is counted like every size of the book,
in its units or in the run's step. The opening quantity
is never reconstructed by adding the old position to the target and subtracting
the closed position. Every existing lot closes in roster order using whole-lot
Flatten allocation, and one new lot opens at the same resolved `Fill::price`.
Close and open effects share one current ticket and the existing financial
commit owner. No selection or partial-close scope participates in this seam.

A valid quote requires a nonflat book opposite to a finite, nonzero target.
Zero or nonfinite targets return `InvalidQuantity`; a flat or same-side book
returns `InvalidCloseTarget`; malformed physical books return `InvalidBook`.
There is no valid no-effect reversal. Callers use `Flatten` to close without
opening. A target that no unit of the book counts returns
`UnrepresentableQuantity` before quoting fees. A submitted order
is also subject to the run's quantity grid and admission rules.

Successful inspection `opened_units` and projected `signed_units_after` give
the signed target as the book counts it. Projection includes the opening's paid
cost once and peeks the fresh cycle; settlement consumes that cycle when it opens. Invalid
projections contain no usable account quote. A quote grants no authority to
apply an execution.

## Costs and marked equity

One fee covers the entire execution, including both legs of a reversal.
A fee in percent or per unit is worked out for each lot closed or opened and added
up. A fee per order, or one named in `Fill::commission_account`, is one sum already.
The lots share the sum by units, the closes in their order and then the opening, and
the last of them takes what is left, so the shares add up to it.

The new lot keeps its share of the fee. Each later cut takes its part of what the
lot still bears, in proportion to the units that it holds then, and the rest keeps
what remains.
Later fee schedule or FX changes do not rewrite a payment already made.

With `NativeRunSpec::ten_digit_money` every share is worked out from the fee and the
size of the whole execution, for a later cut from those of the opening, and rounded
to ten significant digits by itself. No lot takes what is left over.
`inspect_native_settlement` and `project_native_settlement_v1` answer the same way
when they are asked before the first run.

An explicit `Fill::commission_account` overrides the modeled total and can
represent a zero-fee waiver or a negative rebate. A nonfinite quote, or a
nonzero quote attached to a no-effect quantity, is refused.

For a modeled native percent schedule, the resolved notional has the sign of
the fill price: `fill.price × quantity × pointvalue × account FX × rate`.
Thus a positive 1% schedule credits 2 on a two-unit execution at a resolved
price of -100. An explicit negative `Fill::commission_account` is a rebate and
is preserved as such. Excursion fields remain nonnegative magnitudes, so a
flat-price rebate may increase run-up but cannot produce a negative drawdown.

For example, with a cash ticket of 6, opening 3 units and reducing 1 unit
allocates 2 of the paid entry ticket plus 6 for the reduction to the closed
row. The remaining 2 units carry entry cost 4. Flattening those units costs
another ticket of 6: total paid across the three executions is 18.

`marked_equity(price)` is initial capital plus realized PnL and marked open
PnL, minus remaining paid entry costs of every fee type. At an unchanged mark,
a native execution decreases this value by its current charge, subject to
rounding of the individual shares. A rebate increases it.

## Selected exposure and account projection

`execution::SelectedOpeningSet` selects one or more opening identities in the
current position cycle. The separately named selected questions accept
it by const reference; it is not another `CloseScope` alternative or a queued
request field. All fragments of each selected opening participate in roster FIFO
order. Empty sets, zero or duplicate identities, missing openings and stale cycles
are refused before effects. Source adapters construct distinct identities from
`from_entry` or other source predicates; the native owner does not interpret them.
To close them, submit `Flatten` or `Reduce` with a
`native_order::BindOpenings` owner containing the opening handles and cycle.

`project_native_settlement_v1`, `project_native_settlement_scoped_v1` and
`project_native_settlement_selected_v1` quote the resulting physical and account
facts without changing the engine. The projection includes realized balance,
remaining paid entry costs, marked equity, signed exposure and resulting cycle.
It includes unselected surviving lots and any prospective opening's paid cost.
A valid no-effect action quotes the unchanged book at the supplied mark; invalid
input supplies no usable quote. An unavailable fresh cycle throws without
consuming it. Same-side additions retain the existing cycle.

Projection and settlement share allocation and fee logic. The account books a fill
first. The settlement takes from it the two fees and the profit of each closing row,
what the balance gets and the opening fees that stay open behind the cut. The size of
the position, its average price and its open fees are the account's as well, so a lot
that a program changes by hand in the engine's list moves none of these three.
A projection has no booking yet and works the same numbers out from the lots.
Realized balance adds close-row PnL in commit order, and marked equity adds to it
what each resulting lot makes at the mark less its paid cost, in roster order. With
`ten_digit_money` it adds the resulting position's profit from its average price
instead, the paid costs are one sum, and each closing row takes its share out of it.
A projection is data: an order sent later trades against the book it meets then.

## A script's fill

For a source order, `OrderLink::Run::settle` translates the machine's fill
into the closing rows, surviving lots, opening, fee and execution context.
A fill that only opens leaves the standing lots in place and stages none.
The stage's `commit_staged` books that stage. It commits the
financial effects without sampling each cut again: the submitting account
already observes the cuts as they happen. The link labels the newly committed
rows using `first_trade_index` and `closed_trade_count` from the result.
Source risk and day rules belong to the adapter.

## What settlement leaves to others

Settlement asks for no limit and no money: the machine has asked for both before
the trade. A counter of trades, entries or position cycles that has no room for
another one stops the run.

The order machine owns the working orders, and the request journal writes down
what becomes of them.

Settlement is synchronous. It does not reconcile external broker messages or
deduplicate replayed fills; the host owns those responsibilities. An
allocation exception aborts the owning run; callers must discard that failed
run rather than retry a partially committed execution in place. Strong
rollback on allocation failure is not promised.
