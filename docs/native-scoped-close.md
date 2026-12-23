# Scoped native settlement

A close can name the surviving exposure created by one opening request in one
position cycle. It uses the engine's existing physical book, FIFO allocation
and execution fee accounting.

An order names that exposure through its owner: submit `Flatten` or `Reduce`
with `native_order::BindOpening` for one opening, or with
`native_order::BindOpenings` for several. The protected questions below ask
what such a close would do to the present book. They place no order.

## Selector and entry points

`<pineforge/execution_close_scope.hpp>` declares the additive
`pineforge::execution::close_scope_v1` types:

```cpp
struct Book {};
struct OpeningExposure {
    std::uint64_t incarnation = 0;
    std::int64_t cycle = 0;
};
using CloseScope = std::variant<Book, OpeningExposure>;
```

Host classes can use this protected method:

```cpp
execution::SettlementInspection inspect_native_settlement_scoped(
    const execution::Action&, const execution::Fill&,
    execution::CloseScope) const;
```

`inspect_native_settlement_scoped_at` asks the same at a supplied
account-currency rate. `project_native_settlement_scoped_v1` answers with the
account projection.

For several openings, `inspect_native_settlement_selected`,
`inspect_native_settlement_selected_at` and
`project_native_settlement_selected_v1` take an
`execution::SelectedOpeningSet`: the cycle and the incarnation of each opening.

`Book` retains whole-book Flatten, Reduce and Transact behavior. The questions
without a scope ask about Book. Existing C++ aggregate layouts and C ABI
exports are unchanged.

`OpeningExposure` permits Flatten and Reduce only. It selects all surviving
physical fragments with the specified opening-request incarnation, in the
engine's exact current cycle. A partially filled opening request may create
several fragments with that incarnation. Labels and the closing fill's own
incarnation do not select exposure. The trusted caller validates run identity;
the selector itself is a run-local value.

## Physical behavior

Selected Reduce closes at most the selected exposure, in FIFO order within
that selection. Selected Flatten removes every selected fragment. Unrelated
lots retain their identity, order, quantities and historical costs. The cycle
ends only when the whole physical book becomes empty.

The caller supplies an already resolved fill price. Inspection quotes one
execution ticket and reports the surviving whole-book quantity, lot count
and notional. Current costs are allocated across the selected close
rows; paid entry costs remain historical and are divided proportionally
between closed quantities and survivors.

Inspection does not authorize a later allocation. An order trades against the
book it meets at its fill. No roster index, callback, borrowed selector or
saved plan is retained.

## Refusals

Validation first checks finite price, explicit fee, quantity and book
integrity in the existing order. It then checks selected action and target
validity, before zero-effect handling. A zero/absent incarnation, stale or
nonpositive cycle, flat selected book, or selected Transact returns
`InvalidCloseTarget`, and so does a list that names no opening or one twice.
Invalid targets never fall back to Book. A size that no unit of the book counts,
such as one below `0.00000001`, then returns `UnrepresentableQuantity`, but a
Reduce takes what its scope holds, however much it names.

A zero Reduce on a valid target returns NoEffect; a nonzero explicit charge
on that no-effect call returns InvalidAccounting. For example, a NaN price
with an invalid selector returns InvalidPrice, while an absent owner with
Reduce zero and a finite nonzero fee returns InvalidCloseTarget.

A refused question changes nothing and supplies no usable quote.

See [refactor progress](native-refactor-progress.md) for the record of the
native refactor's phases.
