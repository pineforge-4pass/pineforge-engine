# Quantity intent {#quantity_intent}

The `QuantityIntent` type below lives in
`include/pineforge/quantity_intent.hpp`. The [pending-order mirror](@ref live_surface_pending_mirror)
distinguishes an exit's requested amount from the working units on each lot.
An exit waiting for its entry has `NaN` units. Once attached, its limit and
stop share a row. `qty` is the first surviving price's units, even when the
other price has been reduced by its group.

`QuantityIntent` contains exactly one of `Units(amount)`,
`Fraction(numerator, denominator)` or `All`. Fractional requests retain their
original representation; the Pine boundary supplies percentages as `P / 100`
without a floating-point divide/multiply round trip. An absent request belongs
to pending commands outside this exit-request contract. These are request
descriptors, not an additional numerical-admission policy. A fraction made with
`at_least_one_step()` takes one whole step where it comes to less. Without it,
less than one step is nothing.

What an exit gets of a lot is decided by rule 10 of
[the order machine](../order-machine.md). The classes `QuantityRequest` and
`QuantityReservation`, which kept the request together with the units it had been
given, have been removed.

The public `pf_pending_order_v1_t` retains its complete existing field prefix.
Its `requested_partial` and `full_percent_exit_request` fields are deprecated
read-only projections of the request. The request itself stands in:

- `quantity_intent_kind`: 1 when the order names neither `qty` nor
  `qty_percent`, 2 explicit units (`qty`), 3 a percentage (`qty_percent`, as
  `numerator / 100`); 0 when there is no request to report.
- The relevant units or fraction numerator/denominator; inactive values are 0.

The `quantity_reservation_*` fields keep their places and stay zero.
