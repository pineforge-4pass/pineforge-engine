# Exit lifecycle reflection {#exit_lifecycle_reflection}

The existing `strategy_pending_order_layout` / size-limited pending-order C API
exposes named POD fields. Its first 155 descriptors, types, offsets and full
1272-byte prefix are preserved; 163 `legs_` fields append, followed
by the admission model's facts. Query the layout or use
`PF_PENDING_ORDER_FIELD_COUNT` for the complete current field count.

The host reports one row per exit on each lot. Read `limit_price` and
`stop_price` on that same row, even if the optional `legs_` definition
is absent. A waiting exit has a single row before a lot exists.

When `legs_definition_value_present` is one, `legs_definition_*` shows the prices
and distances of the exit's call, with `NaN` for a missing one.
`legs_definition_revision` is the number of that call. It changes with every new
call. `legs_definition_incarnation` is the number of the exit on its lot, which a
new call keeps, or the call's number while no lot exists.

Every other `legs_` field belonged to a second record of each leg that has been
removed. These fields keep their places without a meaning: prices are `NaN`, list
slots `UINT32_MAX` and all other numbers zero.

`scripts/pending_intent_view.json` records the projection source of every
mirror field; `scripts/test_pending_intent_view.py` (CTest
`test_pending_intent_view_schema`) checks all 406 projections and their
approved provenance, and `scripts/test_pending_intent_view_mutations.py`
holds that the check fails on a mutated projection.
