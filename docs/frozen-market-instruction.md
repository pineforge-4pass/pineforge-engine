# Frozen Pine market instruction

The adapter checks the pyramiding cap against the position once, when
`strategy.entry` is called, never at fill. An entry without room is refused
before placement, so no waiting order can be over the cap at placement and
no transaction can keep one. Both `over_pyramiding_cap_at_placement` and
`sbmt_kept_over_cap` report 0 by the cap rule.

## Former source operation and state ownership

The retired same-bar market transaction selector used this placement snapshot:

| Role | Live owned facts | Existing facts consumed |
| --- | --- | --- |
| Ordinary | None | Ordinary sizing and execution state |
| Transaction | Own units; frozen total transaction units | Requested side; immutable placement-cap snapshot |
| TargetedClose | Explicit target entry ID | Original QuantityRequest Units; immutable created-position side |

Only complete role construction and whole-operation revocation are supported.
Transaction and TargetedClose are mutually exclusive; there are no independent
membership, cap-retention or close-side switches. Revocation destroys the active
payload. A targeted close has no second quantity authority: later reservation
changes leave QuantityRequest's original Units amount intact.

A source transaction captures the same expression as before:

    own + opposite position held net of earlier same-bar closes
        + opposite pending entries' own units

A targeted close's buy direction is its captured position side being SHORT.

The own amount must be positive and finite. A positive-infinite total caused
by source-sum overflow remains representable because the prior source capture
allowed it. This is not a validated native execution amount. The existing
finite-total execution guards still exclude it from frozen transaction sizing;
ordinary sizing follows the same prior path. No new overflow admission policy
is introduced by this structural change.

## Former compatibility boundary

The selector required historical close calculation, FIXED sizing, default
FIFO, pyramiding at most one and no costs, slippage, magnifier, stream or
risk extensions.

The selector accepted at most two market entries with distinct IDs. An
unrelated priced order, raw order, bracket, close-all or third market entry
revoked the operations for the whole book. Same-ID replacement and named
cancellation followed by recreation took fresh snapshots.

TargetedClose is intentionally not named ReducePosition. Existing Pine behavior
can materialize an opening artifact lot if the originally targeted side is gone
and a matching entry remains pending later in the source execution order. That
path remains intact. Lowering this source operation into separate generic
native transaction/reduction instructions remains future adapter work.

## Observation and compatibility

The public pending-order mirror (`pf_pending_order_v1_t`, 406 POD fields today) is append-only. Every old
field retains its type, size and offset, including the old full-prefix trailing
padding. The six old `sbmt_*` outputs are derived projections only; they are not
writable engine state. Ordinary/revoked operations project false flags and NaN
legacy quantity values exactly as the old inactive sidecars did.

Six fields append the source kind, own/total units and target ID (char[64],
truncation indicator and full string hash). For a default-sized market entry,
`qty` gives the working units. `frozen_default_qty` gives the size calculated
from cash or equity at the last call the order took, or `NaN` for a fixed
default. A refused amendment leaves that size in place. When only the
closing leg is affordable, `qty` preserves an explicit request. Read
`pine_frozen_market_instruction_transaction_units` for the whole transaction,
including any units that close the opposite position. The broker hash folds the kind and
only its live payload; QuantityRequest and placement facts are already folded
at their owning order. Metadata mutation checks refuse hidden nested fields,
changed variant/enum alternatives, removed or conditional folds, and waivers.
The representation is now adapter-owned over native requests. The frozen public
mirror layout remains append-only and is projected from those facts.
The public C layouts and stream API 1 are unchanged; `PF_ABI_VERSION` holds the C ABI version.

`test_frozen_market_instruction` pinned role construction, amounts in both
orientations, quantity ownership, whole-book revocation, replacement,
cancellation, hash sensitivity, string truncation and the full public prefix
with literal price-100 fixtures and direct native command transitions. It left
the build with the legacy owner; the registered row is its native-route twin
`test_frozen_market_instruction_l4d`, which takes the frozen transaction facts
from real source commands. Neither uses external tapes, expected provider
trades or a grader.
