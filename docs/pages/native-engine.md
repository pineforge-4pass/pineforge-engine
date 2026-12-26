# Native engine {#native_engine}

@tableofcontents

A hand-written C++ strategy runs the **standalone native** path: one
`NativeRunSpec`, one working request roster, one physical lot book, and the
host callbacks below. PineScript is not involved at any point — no
`strategy.*` command, no codegen, no source adapter — and the same kernel
answers a batch, a stream and a C caller.

Subclass `pineforge::NativeStrategyHost`. Configure with `configure_native`,
then `run` or `stream_*`. Submit from native begin/bar callbacks, or between
realtime inputs on the same thread. Do not override the inherited `on_bar`
(it is `final` and refused). Do not write protected engine fields.

**The callbacks.** Only `on_native_bar` (`native_host.hpp:837`) is
pure-virtual: it is the script-bar calculation, and a host that overrides
nothing else is a complete, correct host — every other callback below has a
default that is the established behaviour. The surface is **not** close-only.

| callback | when | section |
|---|---|---|
| `prepare_native_begin` (`native_host.hpp:808`) | once, with the begin's own arguments, before the run starts | *Lifecycle and run identity* |
| `on_native_run_begin` (`native_host.hpp:815`) | once, after the reset, before any bar; the one place `declare_timeframe_subscriptions` and `declare_auxiliary_feed` are legal | *Higher-timeframe series for native hosts* |
| `on_native_input` (`native_host.hpp:818`) | once per accepted confirmed input, before it is aggregated or matched | *Calendar, session, timeframes, warmup* (and the lookahead warning in *Native requests*) |
| `on_native_tick` (`native_host.hpp:822`) | once per accepted realtime print, before it is matched | *Batch OHLCV vs ticks vs quiet* |
| `on_native_timeframe_bar` (`native_host.hpp:829`) | once per delivered bucket of a declared series | *Higher-timeframe series for native hosts* |
| `on_native_bar_open` (`native_host.hpp:833`) | at the modeled opening, before that point's matching pass | *Native requests* (and its lookahead warning) |
| `on_native_bar` (`native_host.hpp:837`) | the script bar's own calculation | *Calculation timing* |
| `on_native_recalculate` (`native_host.hpp:855`) | every calculation of the run, tagged with its reason; the default forwards to `on_native_bar` | *Calculation timing* |
| `on_native_sub_bar` (`native_host.hpp:870`) | after each retained lower-timeframe sub-bar's whole path | *Sub-bars* |
| `on_native_applied` (`native_host.hpp:885`) | once per fill, before the next order is taken | *Native requests* |
| `on_native_print_end` (`native_host.hpp:1391`) | once after the fills at a print, before the next price | *Native requests* |
| `on_native_margin_call` | directly behind `on_native_applied` of a liquidation fill | *Margin and liquidation* |
| `finish_stream_prices` (`native_host.hpp:1399`) | once in `stream_end`, with the bar that the stream leaves open, for a host that takes the price marks of its feed | [Historical to realtime streaming](@ref streaming) |

**The answering hooks** — each is consulted, and each has a default that is
the kernel's own answer: `resolve_execution_terms` (`native_host.hpp:897`),
`validate_execution_precommit`,
`native_stream_marks` (`native_host.hpp:1395`),
`resolve_anchored_level` (`native_host.hpp:928`), `owns_lot_excursions` /
`closed_lot_excursion` (`native_host.hpp:946`) and the hash seam
`hash_host_extension`. Each is documented beside the feature it shapes.

**Bar-open callbacks.** For a C++ host without its own `on_native_bar_open`
the kernel keeps the opening point and its effects but skips the callback. A
host whose own version does nothing can call `declare_native_bar_open_hook(false)`,
and a C host leaves `on_bar_open` unset. `declare_native_tick_hook(false)` and an
unset `on_tick` say the same of `on_native_tick`: the prints are matched as ever, and
none pays for a call. `declare_native_precommit_hook(false)` and an unset
`on_precommit` leave each fill to the kernel's own admission.

**Where to go from here.** *Lifecycle and run identity* → *NativeRunSpec*
(price grid, feed policies, the intrabar path, validation) → *Native requests*
(triggers, intents, owners, groups, brackets, trails) → *Close execution* →
*Margin and liquidation* → *Risk limits* → *Calculation timing* → *Reading the run back* → *Reporting
for native hosts* (the equity curve, the per-bar broker hashes, the closed
rows and their close cause) → *Calendar, session,
timeframes, warmup* → *Higher-timeframe series*, *The auxiliary finer
feed* and *Instrument feeds* → *Batch OHLCV vs ticks vs quiet* → the worked *C++ example* → *Sizing
without a host override* → *Examples* → *Driving the kernel from C* →
*Building the kernel only*.

Headers: `<pineforge/native_host.hpp>`, `<pineforge/native_run_spec.hpp>`,
`<pineforge/native_fx_curve.hpp>`, `<pineforge/native_order.hpp>`,
`<pineforge/native_calendar.hpp>`,
`<pineforge/market_driver.hpp>`, `<pineforge/order_action.hpp>`,
`<pineforge/execution.hpp>`. Enumeration members live in those headers; this
page does not re-list every enumerator. Request-value members live in
`<pineforge/native_order.hpp>`.
`<pineforge/native_toolkit.hpp>` is header-only and additive — the bracket
builder and the id book over the primitives below.
`<pineforge/native_module.hpp>` is separate: it is needed only to export a host
as a loadable module (see @ref native_engine_examples).
`<pineforge/native_c_api.h>` is the C host surface: it drives the same kernel
through a callback table, and what it does not spell in 1.0 is the 1.0 C
boundary table (*Driving the kernel from C*).

Coming from PineScript? **[PineScript to native C++](@ref pine_to_native)** maps
each `strategy.*` concept to its native counterpart
(@ref pine_to_native_map), migrates a small strategy end to end
(@ref pine_to_native_worked), and states how to diff a native port against its
Pine twin (@ref pine_to_native_parity).

## Lifecycle and run identity

`NativeStrategyHost` is noncopyable and nonmovable. The constructor binds the
native consumer; there is no attach/replace switch.

`configure_native(const NativeRunSpec&)` is the only setup. Observation is
`native_state()`. Kinds:

| Kind | Meaning |
| --- | --- |
| `Unconfigured` | Fresh host. |
| `Ready` | Spec staged; not begun. |
| `Running` | `Batch`, `Warmup`, or `Realtime`. |
| `Completed` | `BatchComplete` or `StreamEnded`. Open lots and live requests remain visible, not actionable. |
| `Failed` | A non-recoverable failure is durable: use a fresh host. A cooperative `Aborted` failure is recoverable; `configure_native` may reuse the aborted host with the same session key and a higher run number. |

`RunIdentity` is `(session_key, run_number)`. `session_key` is nonempty UTF-8
and becomes fixed on first successful begin. `run_number` is a positive
integer. A consumed high-water lives **outside** per-run reset and advances
only at successful begin. Later runs on the **same** host need a strictly
larger number. A **fresh** host has high-water zero, so it may replay the same
logical run.

Configure:

- `Unconfigured` → validate/copy the whole spec atomically → `Ready`, or
  `Failed` with no partial apply.
- `Ready` again → `Failed` (`Contract`). Use a new host to change unconsumed
  setup.
- `Completed` → same session key, `run_number` above high-water → `Ready`.
  Prior-run records stay inspectable until the next successful begin.
- `Running` → refused. A non-aborted `Failed` handle keeps its first failure
  and refuses configure; an `Aborted` handle may be reused with the same
  session key and a higher run number.

Begin (`run` / `stream_begin`) is allowed only from `Ready`. Success consumes
the run number, projects the spec onto execution storage, **resets once**
(book, live requests, native events, decision floor), enters `Running`, then
calls `on_native_run_begin()` and bar callbacks. Reset does not clear the
host high-water. Each begin needs its own successful `configure_native`: one configure stages exactly one run. A completed run leaves the host `Completed`, not `Ready`, so a further `run` without a new configure is refused with `native run requires configure_native before each run` and leaves the lifecycle, the run identity and the retained rows as they were. To run again, configure the same session key with a `run_number` above the high-water, or configure a fresh host.

`stream_begin` is one logical begin plus internal warmup, then `Realtime`,
**without** a second public `run` and without resetting lots, requests,
events, ordinals, floor, or identity at the handoff.

`last_error()` is presentation text. `native_state().failure` is the durable
record (`code`, `operation`, optional `ordinal`, `discriminator`, and
allocation-free `context`). Cause/recipient/cursor facts use
`NativeInRunCause` / `NativeInRunRecipient` / `NativeInRunCursor` selected by
`NativeFailureContextKind`; identifiers belong to the failed spec's
`RunIdentity` (`native_failure_context_in_run`, `native_failed_run_identity`).
A foreign run is dropped, not relabeled. Failure copy/move does not allocate.
See `NativeFailureCode` / `NativeFailureOperation` in `native_host.hpp`.

`native_continuation_hash()` folds the resolved timezone identity of the run by
its **content**: the source kind, the effective definition and
`TimezoneIdentityDescriptor::resource_digest`, an FNV-1a 64 over the bytes of
the zone files the resolver actually read. `zoneinfo_root` and `resource_paths`
stay on the descriptor as diagnostics and are not folded, so the same spec over
the same bars answers the same value on a glibc host reading
`/usr/share/zoneinfo` and on macOS reading
`/private/var/db/timezone/tz/2026c.1.0/zoneinfo` (the timezone-content identity change; before it the
paths were folded and no two hosts agreed). What still moves it is a tzdata
release that rewrites the zone's rules — the run then really did read different
rules — so it is an identity to compare, not a source constant: compare it
between runs — to prove that stating a field at its default changes nothing, or
that opting in moves the identity — and pin a constant only where the installed
zone data cannot enter it. For that use `native_run_spec_digest(spec)`
(`native_run_spec.hpp`): exactly the fields the consumer folds into the
continuation identity for a run spec and nothing else, seeded as the consumer
seeds them, so two specs with equal digests drive identical continuation
identities on every machine with the same timezone resources. It is not a
continuation hash and is never comparable with one.

## NativeRunSpec

`NativeRunSpec` defaults are **incomplete**. Empty required strings and zero
capital, point value, or account FX fail validation. There is no
UTC/1-minute/24x7 substitution for a missing native spec.

Required:

- `identity.session_key` nonempty; `identity.run_number` > 0
- `input_tf` and `script_tf` (exact literals; see calendar below)
- `tickerid`
- scheduling `timezone` (must resolve; empty is not UTC)
- `initial_capital`, `point_value`, `account_fx`: finite, strictly positive.
  With `allow_zero_capital` (default `false`; in C the bit
  `PF_NATIVE_SPEC_OPTIONAL_ZERO_CAPITAL` of `optional_mask`) the capital may be
  0, and the report leaves the percentages of the starting capital empty.
  `price_tick`: finite and nonnegative; the unit that slippage and tick
  distances count in. By default it rounds no price: see *Price grid* below.
  `account_fx` is the pre-first-rate fallback; an optional immutable native FX
  curve is staged separately below.

`price_tick` alone is the tick of a native program. The `pricescale` and
`minmove` of `set_syminfo_metadata` describe the instrument to the host and
change no price.

Always set, with documented defaults in the header:

- `ticker`, `type`, `currency`, `basecurrency`, `description`, `volumetype`
  (may be empty UTF-8 except `tickerid`)
- `session`: empty and `"24x7"` are **distinct** all-day literals
- `session_kind`: empty (default), `"extended"` or `"regular"`. The last one
  leaves bars outside the hours out of every declared series of days, weeks and
  months; see *Bars outside the hours* under *Higher-timeframe series for native
  hosts*
- `chart_timezone`: optional observation metadata; empty stays empty and is
  not the scheduling calendar
- `slippage_ticks`: `0` .. `INT_MAX`. A buy adds and a sell subtracts
  `ticks * price_tick` **once**, after the price grid where the run has one. A
  limit without `fill_through` is then held at its own level.
  The terms resolver receives that default; an accepted override is final.
  A tick count whose price distance overflows does not prevent a run from
  starting. A nonfinite resolved price rejects a queued match with
  `NonpositivePrice`; for a current execution it fails the run.
- `fee_kind` / `fee_value`: `Percent`, `CashPerUnit`, `CashPerExecution`;
  `fee_value` finite and ≥ 0. A percent fee is
  `abs(units) × price × point_value × account_fx × fee_value / 100`.
  Cash kinds are account currency per unit or per execution.
- `close_execution`: `NextEligiblePoint` (default) or `AfterCalculation`
- `quiet_interval_bars`: `true` (default) or `false`; C: the word of the same
  name in `pf_native_run_spec_ext_v1` under
  `PF_NATIVE_SPEC_EXT_QUIET_INTERVAL_BARS`. In a run fed by prints, an interval
  in trading hours that passes without one is a bar at the last price, with
  volume zero; in closed hours it makes no bar. With `false` it is no bar, and
  the next print opens the next one. Only `false` affects the spec digest, and the
  continuation hash only in such a run. See *Batch OHLCV vs ticks vs quiet* below.
- `account_fx_at_bar_open`: `false` (default) or `true`; C: the word of the same
  name in `pf_native_run_spec_ext_v1` under
  `PF_NATIVE_SPEC_EXT_ACCOUNT_FX_AT_BAR_OPEN`. Where the account's rate changes
  in time, each price takes the rate in force at its own moment. With `true` a
  chart bar keeps the rate of its opening to its end. Only `true` affects the
  spec digest, and the continuation hash tells the two apart only in a run with
  a curve. See *Margin and liquidation* below.
- `ten_digit_money`: `false` (default) or `true`; C: the word of the same name
  in `pf_native_run_spec_ext_v1` under `PF_NATIVE_SPEC_EXT_TEN_DIGIT_MONEY`. With
  `true` the account rounds money to ten significant digits and sees each print on
  its nearest tick, and a size is its count of `1e-8` units times `1e-8`. Without it
  no money is rounded, a print counts as it is, and a size is the `double` next to
  its decimal. Only `true` affects the spec digest and the continuation hash. See
  *How the account reckons* below.
- `order_rules`: a `NativeOrderRules`, one `bool` for each thing that brokers do
  differently with orders, margin calls and risk limits, all `false` by default; C:
  the word of the same name in `pf_native_run_spec_ext_v1` under
  `PF_NATIVE_SPEC_EXT_ORDER_RULES`, with one bit for each of them. See *The rules of
  a run* below.
- `series_on_chart_grid`: `false` (default) or `true`; C: the bit
  `PF_NATIVE_SPEC_OPTIONAL_SERIES_ON_CHART_GRID` of `optional_mask`. Whose bounds
  the bars of a declared series have: those of the trading hours, or with `true`
  those of a chart's grid. Only `true` affects the spec digest. See *Bars on the
  grid of a chart* under *Higher-timeframe series for native hosts*.
- `series_wait_for_close`: `false` (default) or `true`; C: the bit
  `PF_NATIVE_SPEC_OPTIONAL_SERIES_WAIT_FOR_CLOSE` of `optional_mask`. With `true`
  a bar of a declared series that a short day leaves open waits for the next
  session, whatever `type` says. Only `true` affects the spec digest. See
  *Authoritative bars* under *Higher-timeframe series for native hosts*.
- `closing_prints`: `false` (default) or `true`; C: the bit
  `PF_NATIVE_SPEC_OPTIONAL_CLOSING_PRINTS` of `optional_mask`. With `true` the
  feed of a live run sends one more bar, or trades, stamped at the last close of
  each trading day, and the chart's bar waits there for them. Only `true` affects
  the spec digest. See *The end of a chart's bar in a live run* below.
- `prints_at_breaks`: `false` (default) or `true`; C: the bit
  `PF_NATIVE_SPEC_OPTIONAL_PRINTS_AT_BREAKS` of `optional_mask`. With `true` beside
  `closing_prints` that feed sends them in front of each break inside the day as
  well, such as noon or the end of a night, and the chart's bar waits there, too.
  Without `closing_prints` it does nothing. Only `true` affects the spec digest.
- `calculate_unfinished_period`: `false` (default) or `true`; C: the bit
  `PF_NATIVE_SPEC_OPTIONAL_CALCULATE_UNFINISHED_PERIOD` of `optional_mask`. With
  `true` a batch whose bars end inside a chart period calculates that period
  once, at the end, with the bars there are. See *Calendar, session, timeframes,
  warmup* below.
- `exact_waypoint_execution`: `false` (default) or `true`; C: the bit
  `PF_NATIVE_SPEC_OPTIONAL_EXACT_WAYPOINT_EXECUTION` of `optional_mask`. With
  `true` a market order that waits inside a bar trades at the next of the bar's
  four prices. Only `true` affects the spec digest. See *Native requests* below.
- `allowed_open_directions`: `None`, `Long`, `Short`, `Both` (default)
- `report_policy`: `HostRecorded` (default), `KernelRecorded` or
  `KernelRecordedAtHostMarks`; `report_open_position_at_end`,
  `report_every_look` and `report_entry_fee_when_paid`: `false` (default). See
  *Reporting for native hosts* below.
- `calculation`: `BarClose` (default), or `EachFill`, `EachStopWithFills`,
  `EachPoint` and `EachPointBeforeClose` joined with `|`;
  `max_recalculations_per_point`: `8` (default, any
  value including 0 is legal); `open_bar_view`: `Complete` (default) or
  `OpenOnly`. See *Calculation timing* below.
- `restart_periods_each_year`: `false` (default) counts bars of several weeks once,
  from Monday, 29 December 1969, and bars of several months from January of the
  year 0. `true` counts them in each year: weeks from its first Monday, where the
  days before it belong to the last bar of the year before, and months from its
  January. The last bar of a year can then be shorter. Only `true` affects the
  spec digest. A Pine run sets it when its input or its chart has such bars and
  the two counts differ.
- `max_unfilled_orders`: `100000` (default, `order_machine::kDefaultMaxUnfilledOrders`;
  C: the `max_unfilled_orders` tail of `pf_native_run_spec_ext_v1` under
  `PF_NATIVE_SPEC_EXT_MAX_UNFILLED_ORDERS`). Native and script orders count
  as soon as they enter the book, even if their size is set at the fill.
  Children waiting for a parent to fill do not count; a standing exit does.
  At the cap you can replace an order. A fill or cancellation frees a place.
  Adding another order beyond the cap stops the run with
  `max_unfilled_orders_exceeded`, the attempted `count` and the `limit`.
  Only a nondefault value affects the spec digest. A Pine run sets it
  through its strategy overrides (`StrategyOverrides::max_unfilled_orders`),
  which `PineExecutionAdapter::project` copies into the spec.

Optional, absent unless set:

- `quantity_grid`: finite > 0 when declared. Explicit sizes must be whole numbers of both the declared step and `0.00000001` units, even when the step is finer. Without a grid, explicit sizes and sizes calculated from cash or equity are counted in `1e-8` units: a size within four last bits of a whole count is that count, any other is cut down. For very large sizes the unit is larger (see *What a host gets from a quantity* below).
  If cutting a size to whole steps leaves half a unit (`0.000000005`), a script rounds it up to one unit (`0.00000001`), but a native program refuses that explicit half unit.
- `quantity_tolerance`: finite > 0, in units; two quantities within it are one
  quantity to the settlement (a close within it of a FIFO boundary ends there,
  a dust lot a close reaches closes whole, an explicit size within it of a count
  of `1e-8` units is that count). See *What a host gets from a quantity* below.
- `max_abs_units`: finite > 0; opening cap on the resulting book
- `max_open_lots`: positive; counts the lots left after the proposed fill,
  including the new lot. Pending orders neither take nor free a place.
- `initial_margin_fraction`: a positive fraction for opening a position on
  either side. The maintenance share is zero. With this setting alone, the
  machine never liquidates a position for margin.
- `margin`: separate opening and maintenance fractions for each side. Setting
  both `margin` and `initial_margin_fraction` gives `MarginModelConflict`.
  See *Margin and liquidation* below.
- `subscriptions`: declared higher-timeframe series of the run's own symbol,
  or series reading another instrument's installed feed. Empty is the whole
  default surface; see "Higher-timeframe series for native hosts" below.
- `instrument_feeds`: other instruments' own bars, each with its own close,
  keyed by (instrument, timeframe). Empty is the whole default surface; see
  "Instrument feeds: another symbol's bars" below.

`validate_native_run_spec` / `normalize_native_run_spec` report the first
error field. `configure_native` copies a candidate, normalizes it, then stages
it atomically. A numeric `-0` of the fee or of the initial capital becomes `+0`, and
joined calculation events become the one value of their set; no other literal is
rewritten.

### Feed shape, path order and abort reporting

Four spec fields shape how the kernel *reads* the feed and how it *presents* a
refusal. Each is generic, and all four are folded into the continuation identity
unconditionally, including their defaults; changing any of them changes the
identity.

- `slot_label_policy` (`NativeSlotLabelPolicy` `native_run_spec.hpp:456`) —
  `Canonical` (default) requires every confirmed input to carry its calendar
  slot label (`interval.open_ms`, or the scheduled clipped
  `eligible_open_ms`). `FeedTolerant` accepts a provider's own strictly
  increasing labels instead. Where the input has the chart's timeframe, such a
  bar has no length. So none of the smaller bars of `intrabar` lies in it, and
  the run walks the bar's own four prices. `LegacyTolerant` is the deprecated
  spelling of the same value and hashes identically.
- `legacy_tolerance` (`NativeFeedTolerance` `native_run_spec.hpp:477`) — a bit
  mask of admission exceptions for a tolerated feed shape, separate from slot
  labels because a host may want the tolerant price admission and canonical
  labels. `BatchStructuralBars` accepts any finite price in backtests,
  throughout warmup (including the final close), in live bars, in the smaller
  bars, in the finer feed and on ticks. It also accepts bars and ticks with NaN
  volume, for a feed that has none.
  `WarmupNonNegativeOHLC` alone admits zero during warmup but still requires
  a positive final close. `native_feed_tolerance_enabled` tests one bit.
  `NativeLegacyTolerance` is the deprecated spelling of the type.
- `path_order` (`NativePathOrder` `native_run_spec.hpp:467`) — `Auto`
  (default) keeps the open-proximity rule that decides whether a modeled bar
  walks its high or its low first. `HighFirst` / `LowFirst` state it, so a
  replay or a live host does not depend on that inference.
- `abort_reporting` (`NativeAbortReporting` `native_run_spec.hpp:48`) —
  `Error` (default) presents a cooperative abort as an error diagnostic;
  `Quiet` presents it as a status result, for a host that models cancellation
  itself. It is presentation only: the run still ends `Failed` (`Aborted`).

`timeframe_undetected` is the fifth: a public begin with fewer than two bars
may not establish a timeframe, and setting this flag preserves that state
explicitly instead of inventing a clock literal. It is incompatible with
`subscriptions` (`SubscriptionWithoutTimeframe`) and with `auxiliary_feed`
(`AuxiliaryFeedWithoutTimeframe`).

### The intrabar path

`NativeRunSpec::intrabar` (`IntrabarPath` `native_run_spec.hpp:516`) is a
`std::variant` the spec owns — deliberately a spec value, not a caller borrow,
because matching may need the finer bars later, while sealing an aggregated
script bar:

- `IntrabarPath::none{}` (default) — the confirmed OHLC path only.
- `IntrabarPath::lower_tf{bars, tf, samples, distribution, volume_weighted,
  volume_weighted_min_samples, volume_weighted_max_samples,
  sample_eligibility}` — a **retained** finer feed. It is what makes
  `on_native_sub_bar` reachable, and what
  gives the margin model a sample to re-evaluate at instead of a whole-bar
  waypoint.
  `IntrabarPath::SampleEligibility::ContinuousSegments` (default) matches on the
  whole way between a bar's points; `DistributionSamples` matches at the points
  alone. Each retained bar is walked through its own four turning points,
  whatever the sampling fields ask for, a repeated one included when a leg has
  zero length (an open at its own low). A bar that traded nothing at one price
  (volume 0) is one point, walked once, also with `exact_waypoint_execution`;
  with `walk_still_sub_bars` (in C the bit
  `PF_NATIVE_SPEC_OPTIONAL_WALK_STILL_SUB_BARS` of `optional_mask`) it is walked
  like any other: open, both extremes, close
  (`tests/test_native_intrabar_turning_points.cpp`).
- `IntrabarPath::synthesized{…}` — a sampler over the script bar's own OHLC
  path, with no retained feed; the sampling fields count here alone. Its
  eligibility is point-only by construction, so it carries no
  `sample_eligibility` member and delivers no sub-bars.

`is_none()`, `lower()` and `synthesized_path()` are the accessors. The C
spelling is the `PF_NATIVE_SPEC_EXT_INTRABAR` block of
`pf_native_run_spec_ext_v1`, and `PF_NATIVE_INTRABAR_LOWER_TF` is the only
value that retains a feed. Pinned by the private test `test_native_auto_path` and
the sub-bar sections of `tests/test_native_calc_timing.cpp`.

### Validating a spec

`validate_native_run_spec(spec)` (`native_run_spec.hpp:1197`) answers a
`NativeRunSpecValidation` (`native_run_spec.hpp:1180`): a
`NativeRunSpecError` (`native_run_spec.hpp:1047`) and the
`NativeRunSpecField` (`native_run_spec.hpp:1011`) it first failed on, with
`ok()` and an explicit `operator bool`. `normalize_native_run_spec(spec)`
(`native_run_spec.hpp:1203`) validates and rewrites two things — a numeric `-0`
of the fee or of the capital becomes `+0`, and joined calculation events the one value
of their set — leaving every other literal alone. Neither
allocates on the failure path, neither changes a spec it rejects, and the
field order is deterministic, so a host can report "which field" rather than
"invalid".

`configure_native` runs both over its own copy and answers a
`NativeSetupResult` (`native_host.hpp:378`): a `NativeSetupStatus`
(`native_host.hpp:373`, `Applied` or `Failed`) beside that same validation.
`configure_native_fx_curve` answers the curve's counterpart,
`NativeFxCurveSetupResult` (`native_host.hpp:386`), carrying a
`NativeFxCurveValidation` (`native_fx_curve.hpp:39`) — a
`NativeFxCurveError` (`native_fx_curve.hpp:27`: `LengthMismatch`,
`NotStrictlyIncreasing`, `NotFinitePositive`, `AllocationFailure`,
`WrongPhase`) and the index of the first bad point. Empty parallel arrays are
valid and clear the curve. `validate_native_fx_curve`
(`native_fx_curve.hpp:47`) is the same judgement as a pure query.

`native_run_spec_digest(spec)` (`native_run_spec.hpp:1305`) is the portable
constant described under *Lifecycle and run identity*: exactly the fields the
consumer folds into a run's continuation identity, and nothing else. Each
feature suite pins the refusals of the fields it owns — the
`NativeRunSpecError` rows of `tests/test_native_auxiliary_feed.cpp`, for
instance — and the digest's "a field stated at its default moves nothing"
property is pinned beside the feature that added the field
(`tests/test_native_calc_timing.cpp`, `tests/test_native_risk_limits.cpp`,
`tests/test_native_htf_subscriptions.cpp`).

### Price grid

`price_grid` says which prices of a run go on its tick, `price_tick`. It is
`None` by default, and the C++ and C APIs accept the same three values:

- `None` (0) rounds nothing. `price_tick` only counts distances: slippage,
  `limit_fill_penetration_ticks`, `TrailTicks`, an anchor's ticks and
  `SizePrice::SignalOnTick`. Every booked price is the raw modeled one plus the
  slippage, which adds nothing when the tick is zero.
- `QuantizeFills` (1) compares raw prices like `None` and puts each fill on the
  tick in three steps: the grid, then the slippage, which is itself a whole
  number of ticks, then the bound. A limit without `fill_through` is held at the
  tick of its level on the order's own side, so limit-or-better survives.
- `QuantizeFillsAndTriggers` (2) compares on the tick as well. A resting level
  works at the tick its order needs: up for a buy stop or a sell limit, down for
  a sell stop or a buy limit, and a trail starts like a limit. A print counts at
  its nearest tick with `HalfUp`, and with `Directional` at the next one up or
  down, as its order needs. The order's own level is untouched and stays the price
  a crossing starts from.

`grid_rounding` picks the tick of a fill. `HalfUp` (default) takes the nearest
one, ties away from zero. `Directional` rounds toward the region the order needs:
a buy limit down, a sell limit up, a stop and a market fill to the adverse side.

On a tick of 0.25, without slippage, `HalfUp` and `Directional` book:

| order | `None` | `QuantizeFills` | `QuantizeFillsAndTriggers` |
| --- | --- | --- | --- |
| a market buy at an open of 100.10 | 100.10 | 100.00, 100.25 | 100.00, 100.25 |
| a buy stop at 100.30, crossed inside a bar | 100.30 | 100.25, 100.50 | 100.25 from a high of 100.375 on, 100.50 from a high past 100.25 on |
| a buy stop at 100.50, the bar opens at 100.40 and falls | none | none | 100.50, 100.50 |

Two ticks of slippage add 0.50 to each of these fills. There is no slippage
setting in price units. To model it, adjust the price in your host's
`resolve_execution_terms` hook.

- `QuantizeFills` and `QuantizeFillsAndTriggers` require a positive tick. With
  either sign of zero, configuration fails with `GridRequiresPriceTick` on
  `PriceGrid`.
- The run-spec digest folds the two grid words only when a grid is set.
- The grid shapes the kernel's default resolved price. A host that overrides
  the price through `resolve_execution_terms` owns that value itself.
- **Exactness.** `HalfUp` books `k * price_tick`, which can differ by one
  binary64 step from the decimal literal. `Directional` leaves a price that is on
  the tick in either spelling as it is. A limit written at such a price is its own
  bound in that spelling. With `order_rules.limit_without_slippage` both spellings
  are inside its bound, and `HalfUp` books the first. `trigger_level` shows every
  level as it was written.
- **Levels on the tick.** With `QuantizeFillsAndTriggers` a level that is a tick
  has that tick, however many ticks that is. It can be spelled `k * price_tick`
  or, when the tick is one over a whole number `n`, `k / n`, the double a decimal
  literal parses to. `1 / price_tick` counts as that whole number when it lies
  within one millionth of it, because a decimal tick such as `0.01` has no exact
  double; `k / n` still has to give the level bit for bit.
  With a tick of `1e-8`, `0.23955506` is tick `23955506`,
  although the division gives `23955505.999999996`. With a tick of `1/512`, a buy
  limit at `1.0` stands on tick 512. Every other level goes to the next tick the
  way its order needs, but for a billionth of a tick. Below zero count the size of
  the level in the same way, for the same direction of the price, and turn the
  sign: with a tick of 1, a sell limit or a buy stop at -18.4 stands on -19, a buy
  limit or a sell stop there on -18. A limit is held at the tick it stands on, and
  that is its price when it is met on the way. A stop met on the way takes the tick
  it stands on with `Directional`, and with `HalfUp` the one nearest to its level. A
  level beyond 2^63 ticks has none and stays as written. With
  `order_rules.levels_wrap` its count wraps round in 64 bits, and `trigger_level` shows
  the level it comes to. Every price has then reached a level above 2^63 ticks, and
  none ever reaches one below -2^63 ticks. A trail's stop never wraps.
- **The reached rule.** With `QuantizeFillsAndTriggers` an order's level is
  reached by a print whose tick is the level's tick or lies past it. With
  `HalfUp` the threshold is the last raw price whose nearest tick is still inside
  the region, not the product `(k ± 0.5) * tick`, because a tie goes away from
  zero. With `Directional` a buy stop at 100.50 on a tick of 0.25 is reached by
  any print past 100.25. A trail's best price takes its nearest tick with
  `HalfUp` and the next one on its favourable side with `Directional`. A trail
  that starts at a crossing begins with the tick of its start, and its stop is
  counted from that tick. A way that goes on in the trail's favour doesn't meet that stop.
  A trail's stop on the tick of its best price rides it, and
  the next tick beyond ends the ride. With `order_rules.trail_meets_at_best` the
  best price is the price itself, and only the stop goes to a tick: on a tick of 1
  the stop of a sale, one tick behind 102.6, stands on 101. The distance that a limit needs is counted
  in ticks from the level's tick. On the rest of the stretch in which an order
  came into being, the price has to come to the tick of its level, from either
  side, and the order trades at that level. The price doesn't come to the tick on
  which the order came into being, nor, for the limit of a stop-limit, to the
  tick on which its stop is met. Bought at 100.00 on a way that only falls, a
  sell limit at 100.25 waits for the next corner, and with `AfterArmPrint` so
  does one at 100.00. A crossing starts from the order's level as it was written,
  and a stop already reached at the open starts from the opening print. Under
  `None` and `QuantizeFills` the raw print has to reach the level itself.
- A leg born at a bar's calculation is first tested at the next point (its own
  birth print is excluded), so a `close_execution = AfterCalculation` leg reissued at the
  close and reached by that close's print fills at the next open
  (the private test `test_native_price_grid`).
- **The account sees the price as it is**, or with `ten_digit_money` on its nearest
  tick, as a script's account does. No `price_grid` value moves the
  price at which the account values what is held. Hold 10 units long from
  100 with a `price_tick` of 1: a close of 108.4 makes them worth 84 more,
  not 80, under `None`, `QuantizeFills` and `QuantizeFillsAndTriggers`
  alike. With `ten_digit_money` they are worth 80 more under each of the three.
  The same price stands behind the marked equity, the open profit,
  the open lots with their excursions, the margin call, both loss limits, a
  size in percent of the equity and the equity curve with its extremes. A
  closed trade takes the prices of its two fills as they are. Only the rows
  of a position still open at the end of the run are marked on the tick.
- **For native programs only.** ADR-0001 reserves `price_grid` and
  `grid_rounding` for native hosts. `scripts/check_native_feature_rulings.py`
  checks that the Pine adapter leaves them unset and that native hosts
  use them.

- `examples/native/native_price_grid_strategy.cpp` runs one strategy on one
  tape of prices between two ticks under `None`, `QuantizeFills` with `HalfUp`,
  `QuantizeFills` with `Directional` and `QuantizeFillsAndTriggers`. The same
  market entry books 100.10, 100.00, 100.25 and 100.00, and the breakout stop at
  99.75 fills only under the trigger mode, from a raw high of 99.65.
  `native_price_grid_c.c` checks the same numbers through the C API.

Timeframe arguments on `run` / `stream_begin` must be **omitted/empty or
byte-identical** to the spec. Conflicting values are a preflight refusal:
`Ready`/`Running` is preserved. Magnifier/source-feed arguments are not native
spec fields.

The rich `run(bars, n, input_tf, script_tf, inputs, syminfo, overrides, …)`
overload (`native_host.hpp:2287-2299`) is **not** refused as a source mutation: it
reaches `NativeExecutionConsumer::run_rich`
(`src/native_execution_consumer.hpp:524`), which admits the begin, checks the
timeframe arguments against the spec, preflights and pumps the batch exactly
like the plain overload. `inputs` / `syminfo` / `overrides` are carried only as
`NativeBeginArgs` fields to `prepare_native_begin` — the overrides as the
opaque `overrides_opaque` (`native_host.hpp:673`), which the kernel forwards
and never dereferences. `tests/test_selected_window_routes.cpp` checks that a configured native host completes
the rich route, `tests/test_native_adapter_lowering_l1.cpp` that `syminfo` and a non-null `inputs` pointer
arrive, and `tests/test_run_inputs_overrides_l4d.cpp` that a non-null `overrides` is applied. Use the plain
overload when these extra arguments are not needed. Source **mutation** through the setters is refused (below).

## Native requests

From a native callback in `Batch` / `Warmup` / `Realtime`:

```cpp
submit(request);
replace(handle, request);
cancel(handle);
submit_market(request);
replace_market(handle, request);
```

`submit` / `replace` are the complete host commands. `submit_market` /
`replace_market` keep the existing market-only call sites and must reject
nondefault trigger, capacity, owner, or group extras rather than drop them.
Serialized external C++ calls may command only **between realtime inputs**,
never reentrantly during input processing. A host written in C issues the same
five commands through `strategy_native_submit_v1` / `_replace_v1` /
`_cancel_v1` / `_cancel_all_v1` / `_cancel_where_v1`
(`native_c_api.h:2920-3032`), under the same legality rule; see *Driving the
kernel from C* below.

`WorkingRequestCore` in `<pineforge/native_order.hpp>` is the engine's own. A
host uses the methods above, and any release can change the members of that class.

A C++ caller driving `WorkingRequestCore` directly must set the submit or
replace surface to `General` or `MarketOnly`. A submit origin must be `Host`,
`KernelLiquidation`, or `KernelRisk`. `apply_submit` and `apply_replace` throw
`std::invalid_argument` for an undeclared value before recording
the command. The host methods above supply these values themselves.

`native_order::Request` values belong to `native_order_v9`
(`native_order.hpp:73`); identity types stay `native_order_v1`. Label/comment
remain inert text. The market default path still constructs from:

- `order_action::Transact{signed_units}` — finite nonzero
- `native_order::Reduce{native_order::ExplicitUnits{units}}` — finite positive
- `execution::Flatten{}` — quantity-free whole-book close

General requests also select typed `Market`, `Limit`, `Stop`, `StopLimit` or
`Trail` (closes only) triggers; the `ImmediateRemaining` capacity; and explicit owner/group
relationships. A native order fills whole: a per-point capacity is not
offered, because metering a fill over several points is not the engine's
business. Owner-bound closes use committed opening exposure and
cycle identity through scoped settlement. Group cancellation/reduction is
caused by committed execution events. See the request header for the exact
value types; source-specific Pine lowering remains codegen/adapter work.

A limit is two facts. Its level gates the fill: the modeled path has to reach
it, and a crossing books the level itself while a point already inside the
region (a gap open) books that print. Its bound, which an armed stop-limit
also has, caps the resolved fill at the level after slippage.
`Limit{price, fill_through}` keeps the gate and drops
the bound (market-if-touched): slippage, or a host's own
`resolve_execution_terms` answer, may carry the fill past the level, where a
bounded limit is capped or — for host terms past the level — refused with
`InvalidTerms`. Without slippage or a price grid the two book the same fill; the flag is
durable request state and is folded into the identities whether or not it
mattered. Pinned from a bare host, both sides, in
`tests/test_native_limit_fill_through.cpp`.

At host epoch `engine_script_run_v23` (`native_host.hpp:20`), general requests
also support explicit
`native_order::ReverseTo{signed_units}` and `HostSized`. A `HostSized{Open,
Side}` request binds its units at a matching candidate through the host's
`resolve_execution_terms` override. The host may choose `Transact`, exact
`ReverseTo`, or whole-opposite-book close shape there; it does not supply a
second matcher, book, or cash path. `submit_market` remains the deliberately
narrow market-default convenience surface.

### Selected exposure and current execution

`BindOpenings{{first, last}, cycle}` on a Flatten or explicit-unit Reduce binds
one fixed cohort of already-live opening provenances. All handles must be
unique, nonzero, in this run and physically live in the supplied positive
cycle. Enrollment rejects the entire request if any member is invalid.
Accepted definitions use canonical handle order; execution still closes lots
in physical FIFO order. Later retirement narrows the live subset, while the
immutable definition retains the original cohort. Several fragments of one
opening share its provenance. A new handle with the same label is excluded.
For a C++ host that supplies the handles through an `OpeningReadback`, use
`BindOpenings{{}, cycle, reader}`. Supply the nonempty list in exactly one
form. Both `submit` and `replace` validate the live openings during the call
and freeze the selection, so later matches do not read the caller's reader.

One selected request produces one execution and ticket, even when it closes
several rows. `ExecutionAppliedEvent::scope` uses native `ExecutionScope`
(Book, OpeningExposure, SelectedExposure). Financial `execution::CloseScope`
remains the original two-alternative type. The event's committed row range
identifies actual contributors to a quantity-limited close.

Inside `on_native_bar` or `on_native_applied`, a request accepted or replaced
in that exact callback can be consumed synchronously:

```cpp
native_order::Request request{native_order::Flatten{}, "close cohort", ""};
request.owner = native_order::BindOpenings{{first, last}, cycle};
auto accepted = submit(request);
if (accepted.handle) {
    NativeCurrentExecution command{*accepted.handle, NativeCurrentPriceRule::NearestTick};
    auto preview = inspect_current_execution(command);
    // The adapter may validate its own policy here. Preview is never an apply token.
    if (!preview.refusal && preview.settlement_readiness == execution::Status::Applied) {
        auto outcome = execute_current(command);
        // Applied effects and relationship drains are visible before this statement.
    }
}
```

The command contains only a target and price rule. Membership comes from the
request. It cannot supply another selection, a saved cursor, price, ticket,
or prepared financial plan. Current execution supports Market with
ImmediateRemaining, resolved units, Independent/BindOpening/BindOpenings
ownership and existing groups; current Transact remains Independent.
Priced and waiting requests retain queued semantics and receive an
explicit current-execution refusal, and so does a request bound to a host
roster (`BindCohort`), whose membership is read at the match: it is refused as
`UnsupportedRequest` and fills at the next match like any queued close
(`tests/test_native_current_cohort_refusal.cpp`). Only the chosen target is
consumed.

`current_execution_point()` returns an owning presentation of the active
callback's quote and calendar-derived decision context. AsPresented uses that
price; NearestTick uses the existing rounding primitive. Configured directional
slippage applies once. An ordinary execution notification anchors at its
resolved execution price. A current execution notification inherits its cause's
quote, so a chain does not compound slippage.

With explicit units (`Transact`, `ReverseTo` or `Reduce` with `ExplicitUnits`),
both current execution and ordinary matching trade at any finite price, zero
and below included, also at one that the host names. An order of another size
needs a positive price only where it would open (`NonpositivePrice`).
Opening admission still applies separately.

`NativeCurrentExecutionPreview::settlement_readiness` reports the financial
pre-source preparation boundary. It is independent of the account projection's
status and excludes later counter/lifecycle checks and opening admission.
Refusals leave readiness absent. A HostSized preview can instead report typed
`terms_rejection` or `terms_cancellation`; those are facts about the proposed
terms, not a saved host verdict. Invalid/NoEffect readiness skips source
preflight. Applied readiness requires source preflight even for opening-only
commands whose account projection overflows. Ordered `closed_row_pnl` values
exist only for Applied readiness and use execution's pinned ticket allocation.
Execution revalidates; editing the preview cannot authorize or alter a fill.

The default-empty `on_native_applied(event, context)` notification follows the
Account record and group/owner/dependency drains. Synchronous commands enqueue
notifications FIFO until the outer callback returns and passes the abort check.
Callback depth stays one; event values remain valid during later
submissions. Notifications never automatically execute newborn requests and
have no semantic 64-execution cap. Failure after a physical commit discards the
host; a failed host cannot retry.

Override the protected C++ hook `on_native_print_end(context)` to act on
the book left by all fills at a price. A print with no fills makes no call.
Two orders filled at the same level on a continuous path share one call;
the next level gets its own, even on the same leg. Each sampled or observed
print is distinct, even if the price repeats. The last fill's decision
point is current. You can submit, replace, cancel and execute orders here.
An `execute_current` fill gets its usual `on_native_applied` notification
without starting another end callback for the same print.

The engine fields a run projects from its spec (the capital, point value, FX
scalar and curve, tick, commission and the instrument and zone strings) are
compared with the applied spec before every in-callback execution
(`execute_current`, whose own precondition it is), at run begin, and at the two
ends of every pump: a batch before its first input and after its last, a stream
at each public input (the projection witness change). Every callback and policy-hook boundary
inside a pump checks the cooperative abort alone. A host that writes a projected
field inside a pump — outside the contract, which forbids writing protected
engine fields — fails with `ProjectionMismatch` at the pump's end, with the
pump's operation (`Input` or `Stream`) and ordinal 0; until then the run goes on
with the configuration it wrote, fills and notifications included.

Generated Pine code runs on this same consumer: `source::PineStrategyHost`
derives from `NativeStrategyHost` (`pine_strategy_host.hpp:504`). Its `strategy_`
calls trade on the same order machine. A C++ program built on `PineStrategyHost`
can send native orders of its own beside them. Both stand in one queue, trade by
the script's rules and move one position, and a native order can open a position
too. *Native orders beside a script* below has an example. It says which order
goes first and when a call of the script counts on a native one.
`native_working_requests()` lists the orders of both, one row for each price
that works, and `cancel_all()` withdraws all of them, the script's too. The
script's own `strategy_cancel_all` leaves the native ones alone. A result that
the program books itself with `record_close_trade` changes the net profit, and
with it the equity, the size of later orders and every limit in money, and it
counts for `strategy.risk.max_cons_loss_days`. It is no filled order and leaves
the position alone. The boundary, rule by rule, is
`docs/adr/0001-kernel-adapter-boundary.md`.

A market order trades at an opening, in the round behind a bar's closing
calculation (in runs that trade there), or at once by `execute_current`. One
sent from the notice of a fill or from a calculation in the bar waits for the
next of these rounds. In a run fed by prints every print is such a round. With
`exact_waypoint_execution` it trades at the next of the four prices of the bar, or
of the smaller bar, behind the orders that the way there has met.

With `order_rules.market_trades_on_the_way` a market order has its turn on the way
of a bar too, where the way stands, as in a script's run. One that a calculation
sends at the opening or at a corner trades at that price. One that the notice of a
fill sends trades where that order has traded, and so does a child at market behind
its entry. Where a smaller bar closes, the next price is the open of the next one. A
program that answers every fill with another market order then never gets past that
price.

In every round a program's orders go one at a time: of those that can trade
there, the one that was sent first, whatever its kind, its side and the distance
of its price. A child counts from its own call, not from its entry's fill, and a
replaced order from the replace. Among market orders a lower `fill_priority` goes
first: its `open` in the round of an opening, its `path` in every other round. A
turn that only starts a trail or meets the stop of a stop-limit is a turn like
any other.

Behind a bar's closing calculation only market orders trade: an order at a price
has its first turn at the next opening, also a child whose entry trades there.
With `order_rules.priced_orders_on_close` every order has a turn there, as in a
script's run. One whose price the close has reached trades at the close.

The way of a bar runs in stretches, from one corner to the next. Each stretch
begins with a look at its first price: an order at a price that was sent before
the stretch began trades there if that price has reached it. An order at a price
that is sent inside a stretch of the way, at a price already beyond its level, is
not traded there; it is met on the rest of that stretch at exactly its level, or
from the next corner on. A child is an order from its entry's opening on, wherever
it was sent (see *First match* below). The start of a trail is met like a level. A
trail without one counts from the price at which it was sent. What a notice sends at
the end of a stretch, at a corner or at the bar's close, has one look there, as at every
halt on the way: a close takes the lots that are held or ends, and a trail without a
start begins with that price. The same holds for the notice of an order that trades
where a stretch begins. A limit that needs
`limit_fill_penetration_ticks` is met on a way back only where that way ends.

Behind the fill of a limit that needs `limit_fill_penetration_ticks` the way goes on
from the limit's level, at which it has traded. That holds for what the fill brings:
the limit's children, what the program sends when it hears of the fill, and a close
that gets its first lot there. Every other order has had its turn up to the place to
which the price had come, and goes on from that place. Take a distance of three ticks
of 1, a buy limit at 100 and a way from 105 down to 93. The limit has its turn where the
price comes to 97 and trades at 100. A stop at 99 then closes the new lot at 99, and one
at 98 closes it at 98. All limits at 100 that are due there trade before the way goes on.
A stop at 97 that was sent behind the first of them trades when the price comes to
97 again. A limit that the program sends there, and that needs a distance itself, waits
for a price beyond 97. With `order_rules.way_on_from_distance` the way goes on from that
place, as it does for a script: at 97 both stops have been passed, and either closes the
new lot there. The trail of a child counts the limit's own price first all the same: one
that starts at 100 and stays one tick behind has its stop at 99, and closes the lot at 97.

With `QuantizeFillsAndTriggers` and `HalfUp` the way goes on like that behind every order
that trades short of the price from which its level counts. Take a tick of 0.25, a buy
stop at 100.10 and a way up. The stop has the tick 100.25, so its turn is where the price
comes to 100.125, but it trades at 100.10. That is the price for its children, and 100.00
is the tick nearest to it. So a sell stop at 100.00 trades at once, and a sell limit at
100.25 where the price comes to 100.125 again. An order with another price that is due
there has its turn then as well. If it was sent before the first of these fills, the way
goes back once more, to its own price, but not for the close of a cohort.

The program hears of each fill in `on_native_applied` before the next order is
taken, also between two halts. So it can still cancel or move the orders that
this price has reached, and a close at a price whose turn is still to come meets
what the notice has left. An order at a price that it sends at an opening or at a
corner of the way has its first turn where the next stretch begins, at the same
price. In a run fed by prints its first turn is the next print. With
`order_rules.fills_told_at_next_price` the program hears of all that has traded on the
way to the bar's next price where the way gets there.

Orders that name the same number in `Request::batch` are one batch. In every
round they have their turn together, the lowest number first: the market orders
and the stops this price has reached, purchases before sales, and then the
limits. The program hears of their fills after the last one. A close at a price
that is in the batch meets what the batch has opened before it. To join an order
sent earlier, name the number of its call: `SubmitResult::event_ordinal`, in C
the `ordinal` of its `PF_NATIVE_EVENT_ACCEPTED` event. With one number in every
order, for example 1, all orders of the run are one batch.

`on_native_bar_open` fires at the modeled opening, before that point's matching
pass (`native_execution_consumer.cpp:11855`). A market order sent from it takes
part in that pass. An order at a price has its first turn behind it, where the
bar's way begins, at the same price. In a run fed by prints both take part in the
pass of the print that opens the bar: a limit or a stop that the print has reached
trades there, and a close at a price comes behind all market orders of that print.
With sub-bars it is the first sub-bar's open, also if the chart
gives another one (see *Sub-bars* below). **Lookahead warning:** the
`Bar` it receives is the *complete* script bar — the consumer has already set
`engine.current_bar_ = open_view` (`native_execution_consumer.cpp:11846-11847`), the
complete bar unless the spec asks for `NativeOpenBarView::OpenOnly` — so its
high, low and close are the finished bar's, not what is known at the open. A
host that must decide on open-only information reads
`current_partial_bar()` (`native_host.hpp:983`; C:
`strategy_native_partial_bar_v1`), the lookahead-free bar so far (at the bar
open, the open alone), or declares `NativeOpenBarView::OpenOnly`, which masks this one
callback's bar down to its open. Both are under *The bar so far, and the
open-bar view* below.

`on_native_input` comes earlier still. **Lookahead warning:** it receives the
complete input bar before any of that bar is walked, and an order sent there can
trade at the same bar's open. A host that decides there from the bar's high, low
or close trades at a price that came before them. Use `on_native_input` to
collect data, and send such an order from `on_native_bar`.

Without a declared grid, submit and replace count the magnitude of a `Transact`,
`ReverseTo` or explicit `Reduce` in `1e-8` units before issuing a handle. A size
within four last bits of a whole count is that count; any other is cut down. The
stored size is the `double` next to that count's decimal, with the original sign
(see *How the account reckons* below). The order also
keeps the size as asked for (see *What a host gets from a quantity* below). A
zero count has the same refusal as a zero input. While the book counts in a
larger unit, a size between two units is refused, not cut. See
[order machine rule 18](@ref order_machine). This does not install a grid
in the run spec. The kernel uses the same minimum unit when it converts a
`Sized` cash or equity basis. It does not cut a host's own terms answer.

With a `quantity_grid`, submit and replace check `Transact`, `ReverseTo` and
explicit `Reduce` sizes without resizing them. Each size must be a whole
number of declared steps and a whole number of `0.00000001` units, even
when the declared step is finer. Otherwise the request is refused with
`RequestRejectReason::OffGrid`. For an order that can open, the grid check also
refuses counts above `2^53` declared steps, where two adjacent counts can give the
same `double`.
A `Reduce` can still take a FIFO boundary of its scope in one fill: the head
lot, a prefix or the whole scope, summed in book order. A size nearer to such a
boundary than one unit of `0.00000001` names it. Settlement can move
that sum off the declared grid. At match, the remaining size must be on the
grid, end at a current boundary, cover the whole scope or be above `2^53`
steps, where no `double` lies between two; a margin call, or a close that names
more than is held, can be that large.
Otherwise the request ends with `MatchRejectReason::UnrepresentableQuantity`.
Flatten is not gridded. Rejection does not rewrite the attempted bits.

**Acceptance is not a fill.** `submit_market` returns `SubmitResult`:

- `Accepted` — timeline ordinal + `RequestHandle` `(session, run, incarnation)`.
  Immutable birth is `(acceptance_ordinal, decision_floor)`. On a chart that is
  longer than its input, an order sent in the notice of a fill at a bar's opening
  has the time of that opening, whatever ended the bar. Lots and fees do
  not change.
- `Rejected` — rejection ordinal and reason, no handle.

A full book alone does not prevent submission of a fixed transaction. An invalid market-only trigger still reports `InvalidTrigger`.
The level of an order is a price, and a price is any finite number, below zero too; a distance isn't below zero. Anything else is refused with `InvalidTrigger`.

Ordinary queued fills appear later as `ExecutionAppliedEvent` on the same command history
(`native_events(0)`). Default market requests retain acceptance/incarnation
priority at an eligible matching driver point. Their birth eligibility is
`point_ordinal > birth.acceptance_ordinal` and
`effective_time_ms >= birth.decision_time_lower_bound` (`point_eligible` in
the header). A request accepted on bar *N* cannot fill on that bar’s already
delivered opening. The order machine asks this before it gives an order its turn, and the turn doesn't ask again.

Replace is ordinary and causal: validate first; on success retire that live
incarnation and birth a successor (new handle/priority, predecessor link). The
successor can trade the other side. `ReplaceRejected` leaves the target live. Cancel
live → `Cancelled`. Same-run absent, replaced, or already terminal → `NotWorking`.
Foreign or malformed handle → `InvalidHandle`. Every outcome is an event. Commands never
move lots or cash: at its call an order changes only the queue, and the book changes with fills.

For independent market requests, Reduce/Flatten use **current** exposure,
not the acceptance-cycle book: a flatten accepted while flat can still close a
same-point opening that already filled. If the book is flat at execution,
Reduce/Flatten terminalize `NoEffectEvent`: no execution identity, no fill,
no fee, no physical action. `MatchRejectedEvent` has an event ordinal but
no execution identity. It can report an opening direction, unit or lot limit,
initial margin refusal, a nonpositive price where a positive price is required,
or a quantity the settlement cannot book exactly on the book it met
(`UnrepresentableQuantity`, which ends that request and not the run; see
*What a host gets from a quantity* below). An opening denial rejects the **entire**
Transact, including a proposed close remainder; it does not close old
exposure first. Closing-only Reduce/Flatten remain allowed while opening
limits are already exceeded.

For an `Independent` close at a price (a stop, a limit, a stop-limit or a
trail) the place in the queue decides which position it closes. A close without
an owner meets its lots at its first turn, at the first price after its call,
whether that price has reached it or not. That is its own place: behind the
orders sent before it, ahead of those sent behind it, market or not. The event
list has its `CloseBoundEvent` there. A close that the fill of another order ends
before that turn, as a member of its group, has none. With nothing
held at that turn it ends with `NoEffectEvent`, whatever opens behind it. A market
close without an owner does the same. A replace is a new call. Only a close on a
roster waits for its lots: it is looked at again after the next fill at that price.
A trail that names units asks what is held where its stop is met (*Brackets and
trailing* below), and no fill before that ends it. Once any other close has met
its lots, it ends when their position goes flat or turns. So send the stop for a
new position behind the order that turns the old one. A stop sent before that
order belongs to the old position: it trades ahead of the turn or ends with it.

Query the book with `physical_position()` (`signed_units`, `average_price`,
`lot_count`) and `native_marked_equity(mark)`. `native_events(after_ordinal)`
returns owning snapshots: command, driver, and account rows. Later
commands/reset do not invalidate copies already returned.

The same book lot by lot is `native_open_lots(mark)`: one
owning `NativeOpenLot` per open physical lot, oldest first, carrying the
lot's identity (`ordinal`, `entry_incarnation`, `cycle`), its booking facts
(`entry_label`, `entry_comment`, `entry_time_ms`, `entry_bar_index`,
`entry_price`, `signed_units`), the entry fee still on it
(`entry_commission`) and three fields marked at `mark`: `unrealized_pnl` —
what the lot has won or lost there, less that fee, so the realized balance plus
the rows is `native_marked_equity(mark)`; with `ten_digit_money` the last digits
can differ — and the gross
`favorable_excursion` / `adverse_excursion` the kernel has sampled at every
print and fill the lot was open for, each at the price as it is, with
`mark` folded in. It reads only what the book holds and
moves nothing (no fill, no hash, no row); a NaN `mark` keeps the booking facts
and leaves `unrealized_pnl` NaN. It is the `strategy.opentrades.*` surface of
a bare host; the field-by-field map is in
[PineScript to native C++](@ref pine_to_native_map_trades). A margin call
reduces or closes the lot.
It never opens the other side, unless the run lets it wait (*A margin call that waits* below).
The closed row carries the machine's id and `CloseCause::Liquidation`.

A run-start request uses the first provided input's opening time as its initial
decision floor. An empty batch has no market time or price to deliver.
After the first realtime tick, confirmed-bar input is refused, and ticks are
refused after the first confirmed bar. A time advance is taken with both.

Rows with the same ordinal describe one execution and its account projection.
Process the whole ordinal group before advancing an event-reader cursor.

### Native orders beside a script {#native_engine_beside_script}

A C++ program built on `source::PineStrategyHost` runs a script, and it can send
native orders of its own beside the script's calls. Here the script buys three
units and sells them at 126. The program sells one of them at 120.5:

```cpp
#include <pineforge/source/pine_strategy_host.hpp>

#include <limits>

namespace no = pineforge::native_order;

class TakeOne : public pineforge::source::PineStrategyHost {
    void on_source_bar(const pineforge::Bar&) override {
        const double none = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0) strategy_entry("long", true, none, none, 3);
        if (pine_bar_index() == 1) {
            strategy_exit("target", "long", 126, none);
            submit({no::Reduce{no::ExplicitUnits{1}}, "one", "", no::Limit{120.5}});
        }
    }
};
```

`tests/test_host_orders_example.cpp` runs this class with a tick of 1. The entry
fills at 110. On the way up the native limit sells one unit at 120.5, and later
the script's exit sells the other two at 126.

What to know when both send orders:

- On the way through a bar the order whose price comes first trades first. At one
  price it is the order that was sent first, and a replaced order counts from the
  replace. One that waits for an order of the script comes behind all that the
  script trades together with that order. It ends when the script cancels that order
  or calls it again, also with the same words. A call that is refused ends nothing.
- A native order keeps its level as it was sent, also between two ticks, and the
  price it trades at isn't rounded to a tick. The script's prices are on ticks.
  With a tick of 1 and a rising price a sell limit of the program at 120.6 is met
  before one of the script at 121.
- The run of a script has the words of `order_rules` on (*The rules of a run*). A
  native order beside it goes by none of these ten, as if they were off:
  `zero_level_unseen`, `limit_without_slippage`, `limit_distance_with_smaller_bars`,
  `limit_distance_behind_stop`, `trail_counts_call`, `zero_start_is_none`,
  `trail_meets_at_best`, `group_ends_other_side`, `market_trades_on_the_way` and
  `priced_orders_on_close`. The others hold for it, too, such as
  `limit_distance_at_opening`, `limit_level_at_start`, `chart_open_and_close_trade`
  and those of the account. So 0 is a price like any other for it. A stop of the
  script at exactly 0 hides only the script's own stops behind it. One whose level
  the price has passed unseen trades at the price where the bar's path stops next,
  also when it stops there for an order of the program.
- A native market order that you send inside a bar waits for the next opening, also
  for that of a smaller bar, or for the chart's own close where the smaller bars end at
  another price. In a backtest that calculates at every history tick it trades at the
  next of the bar's four prices.
- The program hears of each fill where it happens, also on the way through a bar.
  It hears of the fills of one batch (`Request::batch`) after the last of them.
  An order that it executes there with `execute_current` trades before the script's
  next order, also when it is the first one that the program sends.
  The script's orders that have yet to trade at that price still wait there. Both
  lists have them, `native_working_requests()` and the script's own
  (`strategy_pending_order_get`), and a cancel takes them away.
  A script that calculates behind its fills does so at the bar's next price
  (`fills_told_at_next_price`). What the program sends in either place has its turn
  on the rest of the bar.
- The program can call the script's functions in such a notice, too. A market order
  trades at the price of that fill, or at the bar's next price if the fill came on
  the way between two of the bar's four prices. While other orders still wait at that
  price, the call trades behind all of them, and its size is for what they leave: an
  entry closes what stands against it then and opens its own units, `strategy_close`
  keeps the units of its call and takes no more than is held, and
  `strategy_close_all` takes all. Called while nothing is held, a close does nothing,
  also where an older order opens there right behind it. If an exit of the same entry
  trades there first, `strategy_close` closes that much less. The limit on entries is
  asked at the call, and once more when these orders are through. One id has one
  order. So a new
  `strategy_entry` or `strategy_order` takes the place of the one that still waits
  there under its id, also on the other side, and a call that is refused leaves that
  one alone. Closes stand beside each other. Several calls in one notice count on each
  other as those of one calculation do. If `strategy_exit` gives an exit that waits
  there another price, it waits for the new price. A stop that the call gives other
  units or another entry still trades there once, with the units that it had. You can
  also send an exit for an entry that still waits there.
- A call of the script counts on a native order only once that has traded. The
  calls that still wait are then measured again, as if the native order had come
  first, also those for the very price at which it trades. An entry closes what is
  there at that time and opens its own units. An exit takes no more than is left of
  its entry's units, and nothing once they are gone. `strategy_close` keeps the units
  of its call and takes no more than is held; with `close_entries_rule_any` it is
  bound to its entry like an exit. `strategy_close_all` takes all that is held.
  With the close rule FIFO, `strategy_close("A")` and `strategy_close_all()` in one
  calculation leave the trades of other entries open, as in Pine: call
  `strategy_close_all()` alone.
- `strategy_close_all`, an exit without an entry's name and an entry on the other
  side also take the units that a native order has opened. By name the script
  reaches none of them.
- The script's limit on entries (`pyramiding`) counts every opening that is held on
  that side, native ones too. It is asked at the call alone. An entry that it refused
  stays refused, and one that it let in stays, whatever a native order closes or
  opens before the entry trades. A native order that still waits doesn't count. So
  where both open at one price, the script can have one entry more than its limit.
- Where the script holds more than its limit on the position
  (`strategy.risk.max_position_size`), its next entry on that side opens a lot with
  units below zero. Beside such a lot a native close takes no more than the position
  holds. The close of one lot takes nothing where the position is zero or on the
  other side than that lot.
- The limits of `strategy.risk` bind the script's calls and not the program's. Behind
  one that is reached, such as `max_drawdown` or `max_cons_loss_days`, native orders
  go on trading, also those that open. The program hears of the close that the limit
  makes, and can stop there by itself.
- An exit with two prices is two rows in `native_working_requests()`. If you cancel
  one of them, the other goes with it.
- A batch that a request names (`Request::batch`) lives as long as one of its
  orders waits. A later request with that number starts a new one.

### Brackets and trailing

A live request is visible without replaying the event log:

```cpp
for (const auto& row : native_working_requests()) {
    row.definition->request;   // the accepted request
    row.remaining;             // what is left to execute
    row.trigger_state;         // where its own trigger has reached
}
std::size_t ended = cancel_all();              // one CancelledEvent per request
std::size_t dropped = cancel_where("bracket"); // by the request's comment
std::size_t gone = cancel_where("entry-7", NativeRequestField::Label);
```

`native_working_requests()` copies owning value rows in live order; later
commands do not invalidate a row already returned. `cancel_all()` answers how
many requests left the book, dependants of a cancelled owner included;
`cancel_where(comment)` cancels the live requests carrying that comment and
counts them. Only a fill that ends its order ends the others of a cancel group, and
with `order_rules.money_at_call` a refusal above the order's highest price. Any other
refusal, a cancel and a replacement concern the one order. An unknown comment is not a command.

`NativeRequestField` chooses which of the two identity texts the predicate
compares: `Comment` is the one-argument form, `Label` addresses the requests
by `Request::label` — the one call that withdraws every live request a host
issued under one of its own order ids. Both are free host text the kernel
only copies and compares, and neither is indexed: each form walks the live
book once, exactly as `cancel_all` does, so a label may be reused, replaced
or left empty with no second copy of the book to keep in step. The C spelling
is `strategy_native_cancel_where_v1(host, text, PF_NATIVE_FIELD_LABEL)`; an
id → handle book a host wants to *re-price* from, rather than a predicate, is
`native_toolkit::OrderBook<Key>`.

A leg can be placed before its owner has a price. `Request::anchor` defaults
to `Absolute{}` — the price written in the trigger. With `FromOwnerFill{offset,
ticks}`, the request stores `fill + offset`, rounded as the anchor says, when
the owner fills, unless the host supplies a price. Acceptance converts an offset
in ticks to price units when `ticks` is set. The anchor applies to `Limit` and
`Stop` prices and to a `Trail` arm threshold. **The rule for the anchored
field is that you do not write it**: leave it at its own absence — the `0.0`
`Limit::price` and `Stop::price` already default to, and either an absent
`std::optional` or that same `0.0` for a `Trail`'s `arm_price`. Writing any
other level is rejected, because the arm would silently overwrite it.
`Market`, `StopLimit`, and any owner other
than `WaitForApplied` are rejected too, because only that relation arms. The
`ArmedEvent` and the working book show the stored price as `Absolute`.
Matching works with that price exactly as with one written in the request. For
example, with a tick of `0.03125` and the default rounding, a sell limit at
`100 + 0.1` reads `100.1` in the book and works there; with
`QuantizeFillsAndTriggers` it still reads `100.1` and works at `100.125`.

```cpp
native_order::Request stop{native_order::Reduce{native_order::OwnerOpenedUnits{}}, "sl", ""};
stop.owner = native_order::WaitForApplied{entry};
stop.trigger = native_order::Stop{0.0};
stop.anchor = native_order::FromOwnerFill{-10.0, /*ticks=*/true};  // ten ticks under the fill
```

#### Anchored legs as bracket children

The host can supply a different request price when the leg arms. The kernel
checks the price, records the `ArmedEvent` and matches the leg.

- **Rounding.** `FromOwnerFill{offset, ticks, rounding}` accepts `Raw`
  (default), `HalfUp` and `Directional`. `HalfUp` takes the nearest tick,
  ties away from zero. `Directional` takes the tick that the price reaches
  later: buy limits and sell stops round down, sell limits and buy stops
  round up, and a trail start rounds like a limit. `HalfUp` and `Directional`
  round the level once, when the child is armed. The `ArmedEvent`, the live
  order and the match all read that one level. `Raw` stores the plain sum. For
  example, on a tick of 0.01 a take-profit 1.003 above the entry works at 1.003
  under `Raw`, at 1.00 under `HalfUp` and at 1.01 under `Directional`. A run with
  `QuantizeFillsAndTriggers` places the stored level like every order at a price:
  on the later tick, so `Raw` works at 1.01 there. `HalfUp`, `Directional` and offsets
  in ticks require a positive tick at acceptance (`InvalidTrigger` otherwise). A level
  beyond every count of ticks stays the number it is.
- **The arm hook.** `resolve_anchored_level(const NativeAnchoredLevelView&)`
  is consulted exactly once per materialization, before the `ArmedEvent` is
  built. The view is read-only: the owner (handle, its fill's ordinal, the lot
  it opened, its resolved price and cursor), the leg (handle, side — a closing
  leg trades against the lot the fill opened — and trigger kind), the
  resolved offset in price units, the run's price tick and `kernel_level`,
  the level the request stores by default: `fill + offset`, rounded as the anchor
  says, so the plain sum under `Raw`. `nullopt` stores it. A returned price is
  stored as supplied. Each can be any finite number, below zero too. A leg whose
  level is no finite number, as when the sum overflows, ends alone
  (`UnsupportedRelation`): its owner has traded, and the run goes on.
  At execution, `NativeExecutionTermsFacts::trigger_level` gives the level of the
  matched trigger as it was written. For a trail this is the stop at its distance
  from the best price, before any grid. A
  throwing hook latches `CallbackException`. The Pine adapter does not
  override this hook. It sends exit terms to the order machine through
  `OrderLink::exit`.
- **Opening after a fill.** Submit the opening as an independent order from
  `on_native_applied` when the event names its parent. The opening gets its
  handle, size and admission at that call. It cannot trade on the parent's
  consumed turn; it follows the rule for an order sent from that hook.
  `WaitForApplied` on an opening is rejected with `InvalidOwner`.
- **The leg a fill names.** A fill's event names the leg on which it was booked.
  An order at a price that answers the open, the high or the low trades first at
  the start of the next leg and names that leg, at position 0. After the second
  extreme that is `Close`, with the bar's closing time.
- **Visibility.** `WaitForApplied{parent, visibility}` — the closing leg's owner
  relation that arms — takes a `NativeArmVisibility`: `Working` (default) or
  `PendingUntilArmed`, under which an unarmed leg is not a working order. It
  is a live, accepted request the whole time; visibility governs
  enumeration, not addressing.
- **First match.** `WaitForApplied{parent, visibility, first_match}` takes a
  `NativeArmFirstMatch`. The arm happens inside the owner's fill settlement,
  at the owner's fill print. Both choices use the price stored at the arm
  and let sibling prices in a cancel group compete for the same units.
  `AtArmPrint` (default) lets a leg match at that very cursor if the print
  already satisfies its level. On the way of a bar that print is the price at
  which its entry trades, before slippage and rounding, also where the way had
  to come farther for it. With `AfterArmPrint` a child sees only the way
  behind the price at which its entry trades. On the rest of that way each of
  its levels is met only where the price comes to exactly that level, from
  either side: a limit, a stop, the stop of a stop-limit and behind it its
  limit, the start of a trail. With `limit_fill_penetration_ticks` a limit is
  met there only on a way in its own direction, where the price goes that many
  ticks beyond it, or exactly where a way back ends.
  From the next corner, opening or print on it is an order
  like any other; the close of a bar is no corner. For example, bought at 98 on
  the way 100, 93, 108.5, 100, a trail with a distance of 1 sells at 107.50
  when it starts at 98 and at 96 when it starts at 97. A trail without a start
  begins at its entry's price under both words, and a market order has no
  level. Both are broker models (a contingent child that enters the book after
  its parent's trade cannot trade on that print; a simulated bracket commonly
  may). They mean the same for an entry that `execute_current` trades.
  The program hears of the owner's fill first. Then a leg can trade there. If the
  owner is an order of a script, what the script trades together with it comes first.
- **Scope.** `WaitForApplied{parent, visibility, first_match, scope}` takes a
  `NativeArmScope`, which names what an armed *closing* leg closes.
  `OwnerLot` (default) is the established relation: the lot the owner's fill
  opened, and nothing a later add brings. `Book` binds the leg, at the arm,
  to the whole position that fill left — its `ArmedEvent` carries a
  `BookClose` for that cycle and side, bound at the fill's cursor, the very
  authority an `Independent` close acquires — so a protective leg placed with
  its entry also covers later adds and settles through the book like any
  other close. A `HostSized` close may wait for its owner only under `Book`
  (the owner-lot relation sizes from the units the owner opened; a book close
  is sized by `resolve_execution_terms` at the match); under `OwnerLot` it is
  still `InvalidOwner`. Both fields fold into the continuation identity only when set,
  each under its own tag, and an unknown value is refused, never read as the
  default. The C request carries both, as `pf_native_request_v1::arm_first_match` /
`arm_scope`, and a working row reads them back (`pf_native_working_v1`).
- **Facts at the arm (measured).** `Reduce{OwnerOpenedUnits{}}` is bound at
  the arm to what the owner opened (`QuantityBoundEvent`); a
  `ScopeFraction` with the default `AtMatch` basis resolves at the candidate
  against the owner's lot. A child can name a group at submit, but it does
  not join while it waits for its owner, under either visibility. A rejected owner
  ends its waiting children (`OwnerGone`). Two rows do not fit a bracket
  child and are recorded, not repaired: a `Sized` intent is never a child
  (`InvalidOwner`), and a `ScopeFraction{AtAcceptance}` freezes the pre-fill
  book at submit. No `SizeTime::AtArm` exists; `OwnerOpenedUnits` already is
  the arm-time size.

The arm chronology of one leg:

1. `submit` — accepted with `Wait` authority (`AcceptedEvent`). Under
   `PendingUntilArmed` it is absent from `native_working_requests()`.
2. The owner fills — its `ExecutionAppliedEvent` seeds the arm drain.
3. The kernel rounds `fill + offset` as the anchor says, and the hook sees
   that level. The kernel writes it or the hook's replacement price into the
   trigger and changes the anchor to `Absolute`. A leg whose level is no finite
   number ends here instead.
4. `ArmedEvent`, the live book and the C working rows show the stored price,
   and matching reads the same one.
5. A priced leg can first match at the owner's print under `AtArmPrint`,
   or on the way behind that print under `AfterArmPrint`. Visibility does not
   change this timing.

What each reader of the live book sees under `PendingUntilArmed`:

| Reader | Before the arm | From the `ArmedEvent` on |
| --- | --- | --- |
| matching | never matches (waiting), under either value | matches |
| `native_working_requests()`, C `strategy_native_working_*` | hidden | listed |
| `replace` / `cancel` / `trail_state` (by handle) | address it | address it |
| `cancel_all` / `cancel_where` (comment or label) | cancel and count it | same |
| reservation / admission / projected-pending | none in the kernel for a resting request (sibling claims filter by reduction scope; admission reads the physical lots) | same |
| report / trade accessors | settled trades only, no request rows | same |
| continuation / broker-state hash | folded (the visibility folds only when set) | same |
| stream mode | the same consumer and book | same |
| `native_events` | the `AcceptedEvent` is there; the history is not the working book | plus the `ArmedEvent` |

The chosen enumeration semantics are *hidden*, not *flagged*: it is the
knob's definition, it is the shadow-row behaviour a broker that shows no
working child before the parent fills needs, and it keeps the C API's
working rows the same enumeration with no layout change. A
`native_toolkit::OrderBook` key bound to a pending child is re-priced by
handle rather than through the enumeration.

Trailing offsets accept the same two spellings. `Trail::ticks` is a
`TrailTicks{n}` offset resolved against the run's price tick at acceptance:
the accepted request carries the resolved price distance and no spelling, so
a tick-spelled trail and its price-spelled equal behave identically bar for
bar. The stop stands where a stop order at the running best less the offset
would: on a tick of 0.01, a tick and a half behind 8.00 works at 7.985, and with
`QuantizeFillsAndTriggers` at 7.98. A price at the stop meets it. A trail with a distance of zero is legal: its stop rides the best price. A price
at the best price leaves it alone; the first price beyond it ends the ride, at the best price. Behind a gap the stop trades at the opening's price,
and among prints at the price of the print, like every stop. A distance too small to move the stop does the same. The call rejects a distance below
zero or a nonfinite one with `InvalidTrigger`, and a tick spelling without a usable price tick is rejected rather than read as a price.

A program's trail is one: what has started stays started, and its best price is
that of the order, for every lot it closes, also one that opens later or stands
alone later. `trail_state(handle)` reads that one trail: it says what the trail has seen at the moment you ask. A running trail has seen the price at which the program stands: the print in a run fed by prints, on a bar's way the price at which the order trades, before its slippage. When that order brings a cohort its next lot, its trail has not (see *Cohorts*). A trail that starts at that very price has its turn by the time of its call: before that turn it still waits. A trail counts from the
first price after its call, for its start and for its best price. Sent on the way
of a bar, from a notice or a calculation, it counts from the price there. A trail
without an `arm_price` that waits for the order that opens, as a child does, starts
at the price at which that order trades, whatever price the fill books and under
either first match. In a run fed by prints it starts with the print, also where that
has jumped over the limit of its entry. In a run on bars no trail starts or moves right after the calculation:
one that waits there starts at the next opening.
With `order_rules.trail_counts_call` a trail counts the price of its call, too. One
whose start that price has reached runs at once, and a close meets its lots with it. A
child counts the price that the fill books for its lot, slippage included.

A print moves a trail's best price first and is then asked whether it meets the
stop, each time as the grid counts it. With `None`, `QuantizeFills` and `HalfUp` a
print counts once, so it can't meet the stop that it has just moved. With
`QuantizeFillsAndTriggers` and `Directional` a print between two ticks counts as the
next tick ahead for the best price and as the next tick behind for the stop: on a
tick of 1 a print at 100.4 puts the best price of a sale at 101, and a stop one tick
behind it stands at 100 and sells there at once. An opening is such a print, and with
`DistributionSamples` so is each point of a finer bar. A print moves all running
trails before the first order has its turn there.
With `order_rules.trail_meets_at_best` an opening and a print move them behind the orders
there, as in a script's run. Behind these an opening also starts the trails whose start it
has jumped over. A stop that it has moved to itself trades where the way goes on, behind
the calculation at the opening of a bar. In a run fed by prints it trades at the print,
behind the account's look. There a trail starts on the way from one print to the next. If
its stop lies at the start as well, the way has met it, and it trades at the second of the
two, among the other stops and ahead of the limits.

On the way of a bar a move in a trail's favour never ends the trail, with either
rounding, neither when it starts on that way nor when another order trades there.
The stop that a way leaves behind at its end is asked where the next one begins: at a
corner at the corner's own price, behind a bar's close at the next opening, whose
price moves the best price first. On the way 100, 103, 99 a sale that starts at 102,
with its stop one tick behind, goes on to 103 and sells at 102 on the way down. A
stop that `best_seed` or a replacement puts beyond the price is met at once, on any
way.

A trail only closes. On an order that names units (`Transact`) a sale closes what is long
and a purchase what is short. It waits for no lot: its best price runs from the first price
after its call, whatever is held. Where its stop is met it closes at most what is held on
the other side there; with nothing there, or with lots on its own side alone, it ends with
`NoEffectEvent`. It never opens. On any other opening (`ReverseTo`, `Sized`, a host-sized
opening) a trail is refused with `InvalidTrigger`.

`Trail::best_seed` says where the running best STARTS (the explicit trailing best seed). Absent —
every trail before the field — the best is the arm's own print: the arm
threshold when a crossing armed it, the first print the trail
sees when it was submitted already armed. Present, it is a floor on that
start: at the arm the best becomes the favourable one of the seed and the arm
print, the higher for a sell trail and the lower for a buy trail. That is the
broker shape of a trail that rides from its activation instead of from the
next print, and the level is the host's own number — absolute (an anchor
moves the arm threshold, not the seed), any finite number. With
`QuantizeFillsAndTriggers` the threshold counts as its tick, and the seed takes the
tick that a print at its price would. The
activation event still reports the print the arm happened at. The request
digest folds the seed only when it is present, so no established hash moves;
its C spelling is `pf_native_request_v1::trail_best_seed`.

**A trail stop a whole number of ticks away is the ladder point it names**
(the integer-tick trailing stop). The stop rides `offset` behind the running best, and a
tick-spelled offset is resolved as `ticks * price_tick` — exact arithmetic on
inexact numbers, so the level could land one binary64 ULP off the point the
count names: `11.44 - 5 * 0.01` is `11.389999999999998792` against the ladder
point `11.390000000000000568`, and a print that IS 11.39 then did not reach a
stop the run put five ticks under 11.44. When the run declares a price tick,
the best is itself a ladder point and the offset is a whole number of ticks,
the level is now derived by index arithmetic and spelled so no ULP hides it
from the side the stop is reached from (`native_matching::ladder_trail_stop`,
`ActivationGrid::ladder_tick`).
A sub-tick best, a fractional-tick offset and a run with no declared tick keep
the raw subtraction bit for bit. The running best is the raw print, and with
`QuantizeFillsAndTriggers` the tick of that print; the stop then works at the tick
like every stop: down for a sale, up for a purchase. Whether a level is
reached is asked once, by the order machine; the activation event reports the
print of that answer.

Re-pricing a trail normally restarts it. `replace(handle, request,
ReplaceOptions{/*retain_trigger_state=*/true})` instead carries the
predecessor's live trigger state — a trail's start and best, an already active
stop — into the successor, also when that names another start or another
owner. A trail takes along exactly what `trail_state` tells at the call, whatever it closes. Predecessor and successor must hold the same
trigger alternative, and a retained best must still produce a representable
level for the successor's offset; otherwise the replacement is rejected and
the predecessor stays live.

Two more options change what a replacement keeps. `keep_handle` can also
change matching when a re-priced parent has waiting children: they retain
their owner and may fill, whereas a plain replace ends that ownership.
`keep_handle` re-prices the request in place: the successor keeps the
predecessor's handle, its place in the chain (no chain-root pair is folded
again), its children and cohort members, and a trail's arm ordinal, and takes
the number a plain successor would have taken as its priority -- queue ties
still rank a re-priced request newest, and the next request is numbered as
after a plain replace. A group member's fill reaches it where the queue holds
it, behind every sibling accepted or re-priced before it, as it reaches a
plain successor: the group's events and receipts come in that order whatever
the handles' numbers (the stable group-recipient ordering; until then a re-priced member
drained behind a younger sibling failed the run with code 2, discriminator 1,
`CoreFailure::InvalidCause`). `keep_binding` carries a close's book binding: at its
next point the successor binds, with no `CloseBoundEvent`, to exactly the book
close the event would have installed when the position has not moved (taking
the timeline ordinal the event would have taken, so every later ordinal is the
plain replace's), and binds as a plain successor does when it has. Either may
be set alone; neither has a C spelling.

`reprice(handle, price)`, in C `strategy_native_reprice_v1`, gives one live limit
or stop another price and changes nothing else: the order keeps its handle, the
lots it closes, its group, what is left of it and the orders that wait for it, so
the stop of an entry that has traded can follow the market. In the order of time
it then stands where 1.16.0's replace put it, behind every order called before.
It is as old as that call, too: fed by prints, a price that the notice of a fill
gives meets the next print first, as an order that is sent there.
A trail, like a market order, a stop-limit and a child whose level still waits
for a fill, has no price of its own: the answer is `ReplaceRejected` with
`InvalidTrigger`, as for a price that is no finite number, and the order works on
as it was. An order that has gone answers `NotWorking`.

The Pine adapter passes relative exits to the order machine. It converts
tick distances to price units, and the machine combines each distance with
the lot's opening price before counting the working level.

Under one exit ID a script takes units from a lot once (`terms`,
`include/orders/call.hpp:66-71`). The machine keeps the ID of a partial exit
with its lot (`spend`, `src/order_machine.cpp:5535-5540`). Changing the
percentage or cancelling the remaining legs does not give that ID a fresh
bracket on the same lot. When the caller repeats the exit, the machine looks
up the ID before it reserves units (`own_exit`, `src/order_machine.cpp:5551-5567`).
An exit cancelled before it fills can still be replaced.
The ID leaves with its lot (`forget`, `src/order_machine.cpp:5542-5547`).
Native hosts choose their own bracket policy.

### From strategy.exit to submit_bracket

`include/pineforge/native_toolkit.hpp` is header-only, Pine-free and additive:
it composes the primitives above and adds no kernel behaviour. A Pine
`strategy.exit("x", from_entry="e", limit=…, stop=…, trail_points=…)` maps
onto one call:

```cpp
#include <pineforge/native_toolkit.hpp>
namespace tk = pineforge::native_toolkit;

tk::BracketSpec bracket;
bracket.parent = entry;                    // the handle strategy.entry returned
bracket.take_profit = take_profit_request;  // limit leg
bracket.stop_loss = stop_loss_request;      // stop leg
bracket.trail = trail_request;              // optional trailing leg
const tk::BracketReceipt legs = tk::submit_bracket(*this, bracket);
if (!legs.every_requested_leg_accepted()) { /* a leg this entry needs is not resting */ }
```

Each present leg is submitted as the parent's `WaitForApplied` child in one
OCA group — group id the parent's incarnation, one cohort per leg, the
caller's `sibling_effect` (default `Cancel`) — in take-profit, stop-loss,
trail order. That is exactly the owner/group shape a host would write by
hand, and the legs' own intent, trigger and anchor are left untouched. A leg
the kernel refuses does not stop the others: the remaining legs are still
submitted.

The receipt says what became of every leg, and nothing about a bracket is
silent. `legs.take_profit` / `.stop_loss` / `.trail` are the handles the legs
rest under and are empty otherwise, so beside each one the receipt carries a
`BracketLegOutcome` — `legs.outcome(tk::BracketLeg::StopLoss)`, or the
`*_outcome` member — whose `state` is one of four:

| `BracketLegState` | what it means | `handle()` | `reason()` |
| --- | --- | --- | --- |
| `NotRequested` | the spec left the leg unset; nothing was submitted | — | — |
| `NotSubmitted` | the leg was asked for, but `spec.parent` was never allocated, so the builder sent nothing and the kernel gave no verdict | — | — |
| `Accepted` | the kernel accepted it | the handle | — |
| `Rejected` | the kernel refused it | — | its `RequestRejectReason` |

`BracketLegOutcome::result` is the kernel's own `SubmitResult` verbatim —
status, event ordinal, handle, reason — so the toolkit spells a refusal in no
vocabulary of its own; `state` is that status widened by the two cases in
which no submit happened. `every_requested_leg_accepted()` is the one
question a host must ask before it treats the bracket as placed: reading only
the optional handles cannot tell a leg that was never asked for from one the
kernel refused, and a refused exit leg that goes unread leaves a position
running without the protection its strategy believes it placed.
`examples/native/native_bracket_strategy.cpp` reads and asserts every leg.

The toolkit is C++-only and has no C spelling. It is header-only composition
over the public request surface — `std::optional`, the request variants, a
class template — that emits no library symbol and adds no kernel behaviour,
so there is nothing for `native_c_api.h` to export. A C host composes the
same bracket from the primitives the C API already carries:
`strategy_native_submit_v1` per leg with `PF_NATIVE_OWNER_WAIT_FOR_APPLIED`
and `PF_NATIVE_GROUP_MEMBER`, which returns `PF_NATIVE_E_REJECTED` with the
same `RequestRejectReason` written out — the refusal this receipt surfaces in
C++ is already unmissable there, one call at a time.

Two more knobs cover anchored legs, both defaulting to "leave the leg as
written": `bracket.anchor_rounding` (an optional `NativeAnchorRounding`,
written onto every present leg whose anchor is `FromOwnerFill`) and
`bracket.visibility` (a `NativeArmVisibility`, written into the owner
relation the builder creates). A `strategy.exit(from_entry="e",
profit=…, loss=…)` therefore becomes tick-spelled `FromOwnerFill` legs with
`Directional` rounding and `PendingUntilArmed`, and the host's own trigger
projection, if it has one, lives in `resolve_anchored_level`.
`examples/native/native_bracket_strategy.cpp` is that shape end to end.

`tk::OrderBook<Key>` is the id bookkeeping a strategy would otherwise write
itself: `submit_or_replace(key, request)` re-prices the key's own request
while it is still working and submits a fresh one when it is gone,
`cancel(key)` ends it and forgets the key, and `handle(key)` reports the
current handle. An unknown key never reaches the host.

Those two commands answer one value each, and the book is as honest about
them as the receipt is about a leg. `submit_or_replace` can issue **two**
kernel commands for one call — a replace the kernel answers `NotWorking`,
then a fresh submit — so its optional handle names neither: a present handle
is a re-pricing in place or a brand new request born behind everything
already resting, and an empty one is a refused replacement (the previous
request untouched and still bound to the key) or a refused submit (the key
unbound), with the kernel's `RequestRejectReason` and event ordinal dropped
in both. `submit_or_replace_outcome(key, request)` is the same call, same
commands, same book state, reporting an `OrderBookOutcome`:

| `OrderBookAction` | what the book did | `handle()` | `reason()` |
| --- | --- | --- | --- |
| `Replaced` | `ReplaceStatus::Replaced`: the key's own request was amended, nothing was submitted | the successor | — |
| `ReplaceRejected` | `ReplaceStatus::ReplaceRejected`: nothing was submitted, the previous request is still working and still bound | — | its `RequestRejectReason` |
| `SubmitAccepted` | `SubmitStatus::Accepted` for a fresh submit; the key holds the new handle | the handle | — |
| `SubmitRejected` | `SubmitStatus::Rejected` for it; the key is left unbound | — | its `RequestRejectReason` |

`OrderBookOutcome::replace` and `::submit` are the kernel's own
`ReplaceResult` and `SubmitResult` verbatim and whole — status, event
ordinal, successor/handle, reason — each present exactly when that command
reached the kernel, so a replace the book abandoned as `NotWorking` before
submitting fresh is reported too, and the toolkit spells a refusal in no
vocabulary of its own. `action` is the one word it adds: the disjoint union
of the two kernel statuses restricted to the four the book stops on.
`submit_or_replace(...)` is `submit_or_replace_outcome(...).handle()`,
exactly.

`cancel_outcome(key)` does the same for the withdrawal. `cancel(key)` answers
`CancelStatus::NotWorking` for three different things — the kernel's own
verdict, a key that was never in the book, and a key whose request had
already left the working enumeration — and the last two reach no host command
at all. The outcome carries `known` (the key was bound when the call arrived)
beside `result`, the kernel's own `CancelResult`, present exactly when a
cancel reached the kernel; `cancel(key)` is `cancel_outcome(key).status()`,
exactly. `examples/native/native_bracket_strategy.cpp` reads a key through
all four actions and both cancel answers.

A finished order's key stays bound until you cancel, reuse or `forget` it.
`handle(key)` still returns its handle, and `size()` counts it. The order
journal records the request, not your key.

`book.storage_usage()` now reports `resident_bytes` and `spilled` for
`std::string`, `std::string_view` and integral keys with unique object
representations, as well as keys with an enabled `tk::OrderKeyCodec<Key>`.
The book stores the exact key bytes and handles together under
`order_cache_bytes` and uses run scratch for the excess. A host codec takes
precedence. Other ordered keys stay in memory; to bound those too, supply
a codec whose bytes are equal exactly when the keys compare equivalent.

## Close execution

`NativeCloseExecution::NextEligiblePoint` (default): a request born at a
script calculation waits for a **later eligible matching point** (next modeled
opening, observed print, or carried open). It does not fill on the same bar’s
already presented open/high/low/close.

`NativeCloseExecution::AfterCalculation`: after that calculation, a modeled
close point matches market orders, still obeying birth ordinal/floor. It is not a
replay of observed prints. An order at a price waits for the next opening, unless
`order_rules.priced_orders_on_close` gives it a turn there as well. In a run
fed by prints orders at a price take part too, each in its own place: they look at the
last print once more. A child at a price with `AfterArmPrint` whose entry has traded at
that print or since then does not see it there either, and waits for the next print.

## How the account reckons

`NativeRunSpec::ten_digit_money` says how a run reckons, and a program may set it
either way. By default the account works in plain `double`s, as version 1.16.0
did. With `true` it counts money to ten significant digits, as TradingView does,
but never coarser than one unit of the currency. The setting decides:

- what an opening needs, what a position needs at a margin call, and the money that
  the call restores: not rounded, or in ten digits;
- a fee: the product written under *NativeRunSpec*, or in ten digits, a percent fee
  for one unit first. A fee in percent or per unit is worked out for each lot that an
  order closes or opens and added up. The lots share this sum, or the one fee per order,
  by units, and the last one takes what is left. A close of a part of a lot takes its part
  of what the lot still bears, and the rest keeps what remains. In ten digits every share
  counts from the fee and the size of the whole order, for a later cut from those of the
  opening, and is rounded by itself, and no lot takes what is left over;
- a trade's profit: less the sum of its two fees, or less one fee after the other;
- a closed trade's return in percent: its profit over its cost, or in ten digits the
  difference of its values at the two prices less the exit fee and then the entry fee,
  over the same cost. The two can end in another last digit;
- the net profit, the account's and the report's in `all`, `longs` and `shorts`: the
  profits added up trade by trade, or the gains and the losses each for themselves
  and then both. The two can end in another last digit;
- the equity, and where it keeps the fees of open lots. By default each lot bears its
  own: the equity is the balance plus what each lot has won or lost less its fee,
  added lot by lot, the oldest first. In ten digits these fees stand among the losses,
  as one running sum. An opening adds its fee, each trade takes its own share out
  again, and what the rounded shares leave over stays in the sum, also when nothing is
  held. The equity is then the capital, plus the gains less the losses and that sum,
  plus the profit of the whole position from its average price. A report that counts
  an entry's fee with its close leaves the sum out;
- the most that a closed lot could have made, and the most it could have lost: not
  rounded, or in ten digits;
- the share of the equity that an order's size comes from: not rounded, or in ten
  digits;
- the price at which the account values what is held: the print as it is, or in ten
  digits its nearest tick of `price_tick` (*Price grid* above). There a trade's
  profit takes a price on the tick as its number of ticks times the tick, which can
  be a last digit away;
- the average price that the open profit of a single lot counts from: the lot's own
  price, or that price times the size and divided by it again, which can be a last
  digit away;
- the price of a fill with slippage on a price grid: the price of its tick plus the
  slippage, or in ten digits a whole count of ticks times the tick, which can be a
  last digit away as well;
- what a size reads as. The book counts sizes in whole `1e-8` units, very large ones
  in larger units, and each of them reads as the `double` next to its decimal. An
  order for 0.7 leaves 0.7 in the position, the open lot, the trade and the events,
  and three lots of 0.1 are a position of 0.3, with a `quantity_grid` and without
  one. With `true` a size is that count times the unit, one product for the whole
  position, and 0.7 reads 0.70000000000000007. Above 22 million units the money can
  take another last digit.

A profit and the balance are not rounded either way. The money rounded can decide an
order: an account of 10123.456789012 opens 101.23456789 units at 100, for they need
10123.456789. In ten digits they need 10123.45679, and the fill is refused.

## The rules of a run

Brokers and platforms treat some things differently, and `NativeRunSpec::order_rules`
says how a run has them. Each word is off by default and holds for the whole run, and a
program may switch on any of them:

```cpp
spec.order_rules.limit_without_slippage = true;
spec.order_rules.money_at_call = true;
```

In C each word is a bit of `order_rules`, and `limit_without_slippage` is
`PF_NATIVE_ORDER_RULE_LIMIT_WITHOUT_SLIPPAGE`. The run of a Pine script has them all on,
`free_side_shut` only where the tick is an even number of price steps, and the settings of
the second table with them. A program that is to trade like that script does the same.
Its prices count in ticks, though, and a script's in price steps. Where a tick is several
of them, such as 0.05 with a price scale of 100, the two can end in another last digit.
A close of the script has the units of its call and can open the other side with them.
A program says that with a `Transact` of these units: its `Reduce` and `Flatten` never open.
With an account at or below 0 send a `Flatten` or a `Reduce`. A `Transact` is asked for
money there even if it only closes; a script's close never is.
`NativeOrderRules` in `native_run_spec.hpp` describes each word in full.

The extra ticks in this table are those of `limit_fill_penetration_ticks`.

| word | on | off |
| --- | --- | --- |
| `zero_level_unseen` | The way of a bar doesn't see a stop or a limit at exactly 0 that is the nearest of its kind. What it runs past there has its turn where the way halts next: a stop at the price there, a limit at its own. Behind the fill the way goes on from where it stands. | 0 is a level like any other. |
| `levels_wrap` | A level that lies farther out than a signed 64-bit count of ticks can reach wraps round and can change its sign. | It stays the number it is. |
| `limit_without_slippage` | A limit has no slippage. | It slips like a stop, as far as its own level. |
| `limit_distance_at_opening` | A limit needs its extra ticks at the opening of a bar, too. | An opening that has reached the limit trades it. |
| `limit_distance_with_smaller_bars` | A limit needs them also in a run with smaller bars or a made path. | A touch is enough there. |
| `limit_distance_behind_stop` | The limit of a stop-limit needs them as well, once its stop is met. | A touch is enough for it. |
| `limit_level_at_start` | Where a stretch of the way begins at just the price that such a limit waits for, the limit trades at its own price. | It trades at the price there. |
| `way_on_from_distance` | Behind the fill of such a limit the way goes on from the price at which the limit has got its extra ticks. The trail of a child still counts the limit's own price first. | It goes on from the limit's own level. |
| `trail_counts_call` | A trail counts the price at which it is sent, for its start and for its best price. Sent with its entry, it counts the price at which its lot is booked, slippage included. | It counts from the first price after its call. |
| `zero_start_is_none` | A trail whose start is 0 runs from its call on, and its best price so far is 0. | 0 is a start like any other. |
| `trail_meets_at_best` | The stop of a trail is an order of its own, which comes into being where the trail starts, and anew at each tick that it moves to. So a price at the stop trades it, also where that is the best price, and it goes behind the stops of its batch that stood on that tick before. Where one price moves several, the trail that began first goes first. It begins when it has both its call and a lot, and keeps that turn in a `replace` with `keep_handle` that leaves its start alone. A stop that stays on its tick keeps its place. If a price has just started the trail, the limits due there go first. Between two prints the trail starts where the way comes to its start; a stop that lies there as well is met and goes with the other stops of the second print. If an opening or a corner has just moved the stop to itself, it trades where the way goes on, behind the calculation; if a print has, it trades there behind the account's look. The best price is the price itself, also between two ticks, and only the stop goes to a tick. | The stop has the place of the trail's call. Where it lies at the best price, the first price beyond trades it. With a price grid the best price is a tick. |
| `group_ends_other_side` | In a group with `GroupEffect::Reduce` a fill lowers the members on its own side and ends those on the other. | It lowers them all. |
| `money_at_call` | An order whose size is known at its call is asked for its money there, without the fee (*The money at the call*). | It is asked at its fill, with the fee. |
| `free_side_shut` | Where one side alone has a margin, an order that would leave units open on the other one is refused while the equity is above 0, unless it is a close or its units are below zero. | It trades. |
| `looks_after_each_lot` | The account looks for a margin call after each lot that a fill closes or opens. With `account_closes_wait` it looks, too, where the way of a bar, or the one from a single trade to the next, comes to the start of a trail for the first time. | It looks once, behind the whole fill. |
| `account_closes_wait` | A margin call and the close of a risk limit wait for their turn and keep their units: what isn't held any more by then opens the other side (*A margin call that waits*, *A close that waits*). | Each trades at the price of the look that finds it, and it never opens. |
| `margin_call_without_level` | A margin call comes also where no price ends the money, as for a long that covers its whole worth and owes a fee. | There is none in such a position. |
| `margin_call_whole_unit` | A margin call sells at least one whole unit, and what is missing counts from the rounded need. | It is cut to whole steps, and if that leaves none, there is no call. |
| `risk_limits_stop_calls` | While a risk limit stops the run, no later call gets units, a margin call included. An exit at a price stands all the same, also one whose entry fills there or that was there when the limit's close is made: it gets its units and a new place at the first look at its lot behind the limit, and until then its group leaves it alone. A call for an exit of that lot brings one, a cancel, also one that finds nothing, a better price of a trail on it, and a fill that takes units from it. Whoever wants the stop back at once calls it again when the day begins. One that has its units keeps them: its price can be moved, and a `replace` of it is refused. | Every call goes on, and its fill is asked for what it opens. |
| `day_loss_at_each_price` | The loss of a day is asked at every price at which the account looks, and the day begins with the equity behind the orders of its opening. | It is asked at the opening of a bar, behind each fill and at the closing calculation. |
| `day_loss_needs_equity` | The loss of a day in money counts only on a day that began with an equity above 0. | It counts on every day. |
| `drawdown_behind_closes` | The drawdown is asked behind each order that has closed units, and nowhere else. | It is asked at the opening of a bar, behind each fill and at the closing calculation. |
| `loss_days_count_open` | A day is lost if the account is worth less at its end than at the end of the day before, open lots included. | It is lost if its closed trades have lost. |
| `market_trades_on_the_way` | A market order has its turn on the way of a bar, too: where it is sent, or where a fill gives it its entry or its lots. | It waits for the next opening, or for the round behind the closing calculation. |
| `fills_told_at_next_price` | The way from one price of a bar to the next is one step. Orders trade on the way, each at its own price. The program hears of all of them where the step ends, calculates there, and the account looks there. A limit for the risk is measured behind each fill, on or off. | The program hears of the fills of a halt at once, and the account looks behind them. |
| `chart_open_and_close_trade` | Where a chart bar opens or closes at another price than its smaller bars, orders trade at that price. | No order trades there. |
| `priced_orders_on_close` | With `NativeCloseExecution::AfterCalculation` every order has a turn behind the closing calculation. | A market order alone, unless the run is fed by prints. |

A script's run has these settings, too. In C a name with `OPTIONAL` is a bit of
`optional_mask` and one with `REPORT` a bit of `report_options`. Any other is the bit of
`present_mask` under which the word with the C++ name counts.

| setting | in C | in a script's run | what that does | by default |
| --- | --- | --- | --- | --- |
| `ten_digit_money` | `PF_NATIVE_SPEC_EXT_TEN_DIGIT_MONEY` | `true` | The account counts money in ten digits and values what is held at the nearest tick (*How the account reckons*). | No money is rounded, and what is held counts at the price as it is. |
| `account_fx_at_bar_open` | `PF_NATIVE_SPEC_EXT_ACCOUNT_FX_AT_BAR_OPEN` | `true` | A chart bar keeps the account's rate of its opening to its end. | Each price takes the rate of its own moment. |
| `margin_call_multiple` of `margin` | `PF_NATIVE_SPEC_EXT_MARGIN` | `4` | A margin call sells four times what is missing (*Margin and liquidation*). | It sells what is missing once. C has no default. |
| `margin_call_covers_cost` of `margin` | `PF_NATIVE_SPEC_EXT_MARGIN_CALL_COVERS_COST` | `false` | A margin call leaves out what it costs itself. | It also sells for its fee and for what its price loses by slippage. |
| `series_on_chart_grid` | `PF_NATIVE_SPEC_OPTIONAL_SERIES_ON_CHART_GRID` | `true` | The bars of a declared series lie on the grid of a chart (*Bars on the grid of a chart*). | They have the bounds of the trading hours. |
| `series_wait_for_close` | `PF_NATIVE_SPEC_OPTIONAL_SERIES_WAIT_FOR_CLOSE` | `true` where the run lists trading days | On a day whose bars stop before its close, an open bar of a series waits for the next session (*Authoritative bars*). | It does so for `forex`, `cfd` and `crypto`. For any other type it comes with the day's last bar. |
| `calculate_unfinished_period` | `PF_NATIVE_SPEC_OPTIONAL_CALCULATE_UNFINISHED_PERIOD` | `false` | Where the data end inside a chart bar, that bar is not calculated. | The same. With `true` a batch calculates it once, with the bars there are. |
| `walk_still_sub_bars` | `PF_NATIVE_SPEC_OPTIONAL_WALK_STILL_SUB_BARS` | `true` with smaller bars | A smaller bar at one price and without volume is walked like any other. | It is a single point. |
| `exact_waypoint_execution` | `PF_NATIVE_SPEC_OPTIONAL_EXACT_WAYPOINT_EXECUTION` | `true` with smaller bars, and in a backtest that calculates at every history tick | A market order that waits inside a bar trades at the next of its four prices (*Native requests*). | It waits for the next opening, also that of a smaller bar, or for the round behind the closing calculation. |
| `quiet_interval_bars` | `PF_NATIVE_SPEC_EXT_QUIET_INTERVAL_BARS` | `false` | In a run fed by prints an interval without one is no bar. | In trading hours it is a bar at the last price, with volume 0. |
| `report_every_look` | `PF_NATIVE_REPORT_EVERY_LOOK` | `true` | Drawdown and run-up count every price at which the run looks, and every fill (*Reporting for native hosts*). | They count the closes alone. |
| `report_entry_fee_when_paid` | `PF_NATIVE_REPORT_ENTRY_FEE_WHEN_PAID` | `true` | An entry's fee counts in the report from the moment it is paid. | It counts with the close that it belongs to. |
| `allow_zero_capital` | `PF_NATIVE_SPEC_OPTIONAL_ZERO_CAPITAL` | `true` | The run may start with a capital of 0. | A capital of 0 is refused. |

A script's run with bars of several weeks or months can have `restart_periods_each_year`
as well (*NativeRunSpec*).

A script's call puts its levels on ticks. A program that is to trade like it sends them there.

In a backtest a program with the settings of both tables and its levels on ticks trades like a
script. Then only its close is different. A close (`Flatten`, `Reduce`) takes what is still
there, never more, and waits for nothing. A script's exit still trades all its units when another
fill at the same price has already taken its lot, whole or in part, as a margin call's sale can,
and so can open the other side, as on TradingView; while a limit for the risk holds, an earlier
fill counts as well. An order at market that is sent while the lot is open doesn't wait for its
fill: it takes its units off the script's exit at its call, and the exit doesn't trade them beside
it. If the order is then refused for its money, the exit stays without them until the script calls
it anew. It also rests while a margin call waits, until that call has sold from its lot or the
script calls the exit anew. It gets back what its group has taken when the script calls it with
something new, when another order cuts its lot, and when its trail moves its stop, and one that its
group has emptied comes back the same way. Lowered again after that, it also gets its units back
when the script calls another exit for its lot or cancels something. The same call once more gives
it nothing. A program's order stays lowered until the program replaces it, and an emptied one has
ended. A script's close at market keeps its units like an exit.
A program sends a `Transact` for that, which needs an account above zero.

A script's close of everything counts the orders at market that the same calculation has sent
before it. By default it leaves alone what they open, takes no more than they leave, and does
nothing where one of them uses up a whole lot. So beside such orders a program that is to trade
like the script names the units, and sends no close where the script's does nothing.

With `close_entries_rule_any` it is one order for each lot, so each pays its own fee, and it covers
later lots as well, as an exit does, until no lot is left. Purchases fill first. So the lot that an
order at market of that calculation adds to a long position is closed, too. The one that it adds to
a short position stays, because the close has taken the last lot by then; where another exit has
kept units of an older lot, the close goes on and takes the new one, too. A program sends a close
for each lot; for a lot that is still to open, that close waits for its entry. `Flatten` takes the
same units from the long position with one order and pays once.

A script's exit looks after its own lot. Where an earlier fill has cut the lot of an exit, or the
entry has opened fewer units than it has because it turned the position, the exits of that lot
share what there is: the one called first has its units first, and the next one gets the rest. One
that a fill has left with fewer units goes behind the orders that wait. A program's close keeps
its units and its place. `replace`, called in the notice of that fill, gives it other units and a
new place, and `reprice` at the same price the new place alone. A close that trades before then
takes the units that it names. A script's call that changes the comment alone leaves the exit in
its place; a program's `replace` gives its close a new one.

Three more turns need a call of the program. When an order at market trades that was sent while the
lot was open, all exits of that lot go behind the orders that wait, also one that keeps its units; a
program does that with `reprice` for each of its closes there, in their order. Called again before
its entry trades, a script's exit keeps its turn among the exits of that entry, and a program's
close goes behind them; so the program sends those that stood behind it again. And a close that is
sent in the notice of a fill comes behind all fills of that round. If another fill of that round was
of its group, the script's exit has been lowered or ended by it; the program does the same to its
close when it hears of that fill.

A script's exit with a stop and a trail has one stop, the nearer of the two. Two closes in a group
do the same on a bar's way; where an opening or a single trade jumps over both, the older one has
its turn first.

With several lots a script closes the oldest first by default, whichever entry its exit is for. A
program's close that is sent with its entry does so under the scope `NativeArmScope::Book`, with
the size `OwnerOpenedUnits` or with units of its own. One that is sent later names the open lots
with `BindOpenings` and its units, and it names them anew when those lots hold fewer units than it
has, because a younger close has taken some. With `close_entries_rule_any` a script's exit closes
its own lot, like a program's close that waits for its entry or names that lot with `BindOpening`.
A script's margin call then closes its units on every lot, a program's closes them once, from the
oldest lot on.

Behind a limit for the risk a script's exit gets its units back with the first look at its own lot,
and a program's close that names several lots with a look at any of them.

## Margin and liquidation

Use `NativeRunSpec::margin` to set two fractions for each side. The initial
fraction limits openings. The maintenance fraction tells the order machine
how much equity the open position needs. For example:

```cpp
NativeMarginModel margin;
margin.initial_long   = 0.5;
margin.initial_short  = 0.5;
margin.maintenance_long  = 0.25;   // absent = that side never liquidates
margin.maintenance_short = 0.25;
margin.margin_call_multiple = 1.0;
margin.margin_call_covers_cost = true;   // the default: a call also covers its own fee and slippage
margin.liquidation_label = "";           // empty = "Margin call <n>"
margin.liquidation_comment = "";         // empty = "Margin call"
spec.margin = margin;
```

At a price of 100, opening 20 units at the fractions above takes 1,000
of equity if the point value and conversion rate are both 1. Holding the
same position at that price requires 500.

**Opening admission.** With a model set, `initial_long` and `initial_short`
replace the single margin fraction. The kernel asks for the money at the fill
of an opening, at the price and the rate of that fill. The fill is refused with
`MatchRejectReason::InitialMargin` when
`resulting_abs_notional × initial_<side> > marked_equity − ticket`.
An order that takes its size from money (`Sized`) gets the units that the money
buys, even if their product is a last bit above it: 3.3 buys 3 units at 1.1,
though 3 × 1.1 is 3.3000000000000003.

The notional is that of the whole position the fill leaves, so an opening
pays for what is already held as well. A refused order trades nothing, not
even the part that would close. An order that only makes the position smaller
is never asked. Of a sale larger than the position held, only the short it
leaves has to fit.
At a price at or below zero an opening is not asked for money, its fee included,
whatever the account holds. The fee is booked as always and can take the account
below zero.
Until its price comes the order waits, and sending it asks for no money. The
steps of a ladder can all wait, and those trade that the money reaches.

A size frozen at the call (`Sized` with `AtAcceptance`) is asked twice: at the
call, at the price and the rate its units were worked out with, and again at
its fill. If it does not fit at the call, the call returns
`PlacementAdmission` and the order never stands. The host is asked at the fill
alone. There `AdmitWithHostMargin` covers a shortfall; at the call nothing
does.

**The money at the call.** With `order_rules.money_at_call` the kernel asks for
the money when an order is sent, if the call knows its size: a `Transact`, a
`ReverseTo`, or a `Sized` that is frozen there (`AtAcceptance`). The whole
position that the order leaves has to fit the equity, at the price and the rate
of the call and at the order's own level. The fee isn't counted, and neither are
the orders that still wait. If the money falls short, the call returns
`PlacementAdmission`, the order never stands, and no order number is used up.

An order that stands keeps the highest price up to which the equity carries it at
the rate of its call. With 10,000 at a margin of 1, a hundred units reach up to
100, or up to 111.1 at a rate of 0.9. The fill compares its price with that one
and asks for no money. Above it the fill is refused with
`MatchRejectReason::InitialMargin`, the host isn't asked, and the others of a
`Cancel` group end as they do when the order trades. What trades is booked at the
rate of its fill. A close at market that still waits changes nothing here: a
`ReverseTo` behind it keeps the highest price of its whole target, where a
script's entry counts the units that are still held.

An order that only makes the position smaller is asked as well: what it leaves
has to fit. A close (`Reduce`, `Flatten`) never is. A `replace` is a new call: if
it is refused, the first order stays as it was, and if not, the new one has a
highest price of its own. A size that is known only at the fill (`AtMatch`,
`HostSized`) is asked for there, as without the setting, and so is a size or a
shape that the host gives an order at its fill. A host that covers shortfalls
itself (`AdmitWithHostMargin`) leaves the setting off, and its orders are asked
at the fill as before.

What is refused for want of money, at the call or at the fill, the run counts,
closes apart, and says it in one warning, `entries_not_paid_for`
(@ref report_schema).

A zero initial fraction removes the opening requirement on that side.
Omitting maintenance disables both the maintenance check and the liquidation
level for that side. A side without any margin says so with an initial fraction
and a maintenance of 0: no money is asked for its openings, and no margin call
comes. A side that has an initial fraction of 0 and names no maintenance fails
configuration with `MarginSideUndeclared`, so that none is forgotten. For an
opening limit alone on both sides, set `initial_margin_fraction` instead of
`margin`.

**The liquidation level.** With a maintenance fraction for the live side, the
kernel solves the one price where the marked equity meets the maintenance
requirement:

```
equity(P)   = capital + realized − open entry fees + dir × (P × Q − Σ qty×price) × pv × fx
required(P) = Q × P × pv × fx × maintenance
L           : equity(L) == required(L)
```

`fx` is the account rate in force at the price's own moment. A curve point
counts from its own time on; before the first one the rate is `account_fx`.
The open, the high and the low of a confirmed bar have the time of its open.
The close and the closing calculation have the time of the next open, so a step
at that time already counts at the close. Every price of a smaller bar has the
opening time of that bar. The machine uses the rate for equity, the requirement
and the level `L`.

With `NativeRunSpec::account_fx_at_bar_open` a chart bar keeps the rate of its
opening to its end, its close and its closing calculation included.

The same rate applies to sizing, execution terms, settlement and risk. A size
frozen at the call keeps the rate of the call, and a commission the rate at
which it was paid. A margin call trades at the moment of its price. A current
execution, its preview and the close of a loss limit take the rate at the
callback's moment, or at the decision floor if that is later. In a run on
confirmed bars without smaller ones that floor is the time of the next open,
in a callback at the open too. `native_liquidation_price()`,
`native_open_lots(mark)` and `native_marked_equity(mark)` have no moment of
their own and answer at the rate of the instant the run presents.
The terminal row uses the last equity
point's time, or the current bar's timestamp if there is no point. Its
rate is the one in force when the last input bar opened.

Both sides are affine in `P`, so `L` is unique unless the slopes coincide —
`maintenance == 1.0` on a LONG, where equity and requirement move together and
no price solves the breach. `NativeStrategyHost::native_liquidation_price()`
answers `L`, or `nullopt` when the run declares no model, the side has no
maintenance fraction, the book is flat, or no finite price solves it. It is
the exact level: no tick rounding, which is a source-layer spelling.

**When equity falls short.** The account looks at an opening, at every corner of
the way, behind every fill and at the close. Each look uses the signed price at
that point, so below zero a call requires equity to fall below a negative
requirement. In a run fed by prints the account looks at every print. Such a run
can have more margin calls than the run on its bars, and smaller ones.
A margin call trades at once, at the price at which the account's look finds the shortage: an open, a corner of the way, a close, a tick, the price of a fill. It carries no highest price. A run can also let its calls wait for their turn (*A margin call that waits*).
The program's orders that the same price has reached trade first, one after the other. Then the account looks, with all their fees booked. The host has heard of these fills by then.
A margin call sells the shortage times `margin_call_multiple`, cut to whole steps and at most what is held. If that leaves none, there is no call. With `order_rules.margin_call_whole_unit` it sells at least one whole unit, or everything where a step is larger, and what is missing counts from the rounded need, to the last bit.
The shortage is the missing money divided by the margin that one unit requires. At a price of 0 a unit requires none, so a look there makes no call.
With a multiple of 1, less than one step of the shortage can stay uncovered. That part makes no call of its own.
The missing money is the difference of two sums. If it comes to no more than four last bits of the larger sum, nothing is missing. A call that lies that close below its next whole step sells this step as well, never more than one, so the next look finds nothing in what this one leaves. The last bits alone make no call.
A call also covers what it costs itself: its fee, and what its price loses against the price of the look, whether by the run's slippage and price grid or because the host names another price in `resolve_execution_terms`. A fee per order is added to the missing money. What each unit costs is taken off the margin that the unit requires. If nothing is left of that, no sale restores money and the call sells everything that is held.
The cost makes a call larger, but it makes none: where the shortage alone leaves no whole step, there is no call.
The host is asked for that price once for each call, before its units are fixed. It sees the units that the call would sell at the run's own price, and a price that hangs on the size has to go by those. The price that it gives holds for the units that are sold. A price better than that of the look makes the call smaller, because each unit restores more money. If the part of a step that is cut off then makes a whole step at the price of the look, the call sells one step more. So it always sells at least one.
At one price there is one call. With a multiple of 1 or more, less than one step is missing behind it at that price. With `ten_digit_money` and no declared step a small second call can follow at the next look, because the money to restore is rounded to ten digits first.
With `margin_call_covers_cost = false` a call leaves its cost out. What the cost takes is then met at the next price at which the account looks, or behind a fill of the program at the same price, by another call with a cost of its own.
What the program trades in the notice of a call is looked at with the next price.
A long with a maintenance of 1 is never called: no sale restores its money. A maintenance within `1e-12` of 1 counts as 1, so the sum 0.7 + 0.2 + 0.1 does too.

The first call is `Margin call 0`, and every further one takes the next number.
That is the label of its order and the exit id of every trade it closes, and
`Margin call` is the exit comment. A program can put its own words there:
`liquidation_label` and `liquidation_comment`, in C `margin_liquidation_label`
and `margin_liquidation_comment`. They name every call of the run alike, and
one that is empty (in C also `NULL`) leaves the run's own. The notice below
keeps the number, as `id` in C++ and as `number` in C, so a program still knows
which call it is.
The two names fold into the spec digest only when one of them is set.
A call is accepted and trades in one step. Its accepted event comes right before
its fill, and it is never among the working requests. The kernel asks
`resolve_execution_terms` about it right before it is accepted, and
`validate_execution_precommit` like about every other order. A call that the host
refuses trades nothing. The next look then makes a new one if money is still short.

**A margin call that waits.** With `order_rules.account_closes_wait` a call doesn't
trade at the look that finds the shortage. It waits for its turn, which comes at the
first of these places:

- where the bar's way goes on from the price of that look, behind the calculations
  there. If the look was where the way has first come to the start of a trail
  (`looks_after_each_lot`), the turn comes at once, ahead of the calculations and of the
  stop of that trail, and at an opening, a corner or a print the account looks once more.
  Where the start lies between two prints, the turn comes at the second one;
- at the next opening or print;
- behind a calculation at a print, at the price of that print. The account looks again
  at the next one;
- at the end of a bar that is fed by trades, at the closing price and ahead of the
  closing calculation. The account looks behind it;
- behind the closing calculation, at the closing price.

The call has its turn behind all orders that wait when the money runs short, and ahead
of those that are sent later. So an order far from the price changes nothing for it. If
the newest of them names its batch (`Request::batch`), the call is one of that batch and
goes among its orders as one more of them, a buy before a sell. If no order waits then,
the call goes first. It keeps its place when that order is cancelled or replaced.

It trades the units of its look, also if the money has recovered since. **What isn't held
any more at its turn opens the other side, as an order of a script does.** Where the
program has closed everything by then, that is the whole call. No limit of the run and no
money is asked about it. A program that wants its account's closes never to open leaves
the word off.

Its highest price is the one up to which the equity of the look carries what the call
leaves of the position. Above it the call is refused with
`MatchRejectReason::InitialMargin`, and the next look counts anew. The host is asked for
the price at that turn and can't change the units by it. So the call covers its fee and
what the run's own slippage and price grid take at the price of the look, but not what
another price of the host loses.

Behind the closing calculation the account looks at the closing price once more, unless
the host has refused the call there. What it finds waits for the round of the orders on
the close, or for the next opening. If an order that was sent before a waiting call
trades in that round, the call has its turn there too, and the account looks behind it.
Where the last smaller bar closes at another price than the chart, the account looks at
both, and a call that either of them brings trades at the chart's close.

A look that finds money short while a call waits withdraws that one, and the new call
takes the next number. `cancel_all()` takes a call away as well. With
`order_rules.risk_limits_stop_calls` none is made while a limit stops the run. The
close of a risk limit waits in the same way and takes the place of a call that waits.
Only that of the lost days stands beside it (*Risk limits*). A look that finds money
short takes the next number in these cases, too, so the numbers can have gaps.

**One notice per liquidation fill.** The host hears of a liquidation like of every other fill,
through `on_native_applied`. `on_native_margin_call` follows it directly, with a
`const native_order::MarginCallEvent&`. In C `on_margin_call` gets that event's row and returns 0
to go on. `strategy_native_margin_call_v1` reads the whole call by the row's `ordinal`, there and
wherever the event history is. The host can record the fill but cannot change the decision.

| Field | Meaning |
|---|---|
| `mark`, `fill_price` | The booked price of the sale. C has `mark` alone |
| `side`, `units` | Side of the position that was cut, and the units liquidated |
| `position_before`, `position_after` | The position on either side of the sale, below zero for a short |
| `equity` | Account equity behind the sale, at its price and with its fee taken off |
| `required` | Maintenance margin of what the sale leaves, at its price |
| `liquidation_price` | Where the money of what is left ends, 0 when there is no such price |
| `definition`, `applied`, `cursor` | The account's order, the event of its fill and the point of the fill |
| `id` | The numbered name, also the closed trade's exit id when the program sets no `liquidation_label`. C has its number alone, as `number` |
| `bar_time_ms`, `ticket` | The opening time of the fill's bar in milliseconds, and the order's ticket key |

A sale of the whole position leaves `position_after`, `required` and `liquidation_price` at 0.
Where a call that has waited opens the other side, `units` is what it has closed, and
`position_after` lies on that side.
The event stands in the run's event history as well, directly behind that of its fill.

### Risk limits

`NativeRunSpec::risk` is the generic account-risk block, and it is opt-in. A
spec that leaves it unset measures nothing, appends no event, refuses no
opening and folds nothing new into the continuation digest. The existing
per-opening caps — `max_abs_units`, `max_open_lots`,
`allowed_open_directions` — are unchanged and independent of it.

```cpp
NativeRiskLimits risk;
risk.max_drawdown = NativeLossLimit{1000.0, false};       // account currency
risk.max_intraday_loss = NativeLossLimit{2.0, true};      // 2 % of the basis
risk.max_consecutive_loss_days = 3;
risk.max_fills_per_day = 10;
risk.day_basis = NativeRiskDay::SessionDay;               // or CalendarDayInTimezone
risk.action = NativeRiskAction::BlockOpenings;            // or FlattenAndBlock
spec.risk = risk;
```

**Where it is measured.** At three points of every script bar: its open, before
the open's orders trade, its own close calculation, and behind each fill, once
the program has heard of it. The mark is the marked equity at that point's own
price — the bar's open, its close, or the fill's price — so an open profit
raises the peak and an open loss counts. A breach that first exists at the close
is therefore acted on at that close: the openings of that same calculation are
already refused, not the next bar's. A breach between two of these points counts
only if it still stands at the next one.

**Measured otherwise.** Three words of `order_rules` change this, each for one
limit. With `day_loss_at_each_price` the loss of a day is asked at every price
at which the account looks: at each price of the bar's path, at each print of a
live bar, at each halt that trades, and with `looks_after_each_lot` between two lots of
an order and at the start of a trail. The day's opening equity is then the one behind the
orders of its opening. With `drawdown_behind_closes` the drawdown is asked behind
each fill that closes units, and nowhere else. The peak is the highest equity of
these moments alone, beside the first one of the run, so a profit that comes and
goes between two closes doesn't raise it. With `loss_days_count_open` a day is
lost if the account is worth less at its last price than at that of the day
before, open lots included. Limits that one price reaches together have an event
each and share one close.

| limit | breach | block lasts |
| --- | --- | --- |
| `max_drawdown` | the marked equity, open lots included, has fallen from its running peak by at least the limit (percent: of that peak) | to the end of the run |
| `max_intraday_loss` | the marked equity is below the day's opening equity by at least the limit (percent: of that opening equity) | to the end of that day |
| `max_consecutive_loss_days` | N consecutive days have each closed with a realized loss | to the end of the run |
| `max_fills_per_day` | N applied fills within the day | to the end of that day |

A percent limit is out of 100. It is breached unless less is lost than
`basis * (percent / 100)` at the moment of the test, the division first. Limits
are tested in the order above, and by default one point reports at most one breach.

**Counting fills.** `max_fills_per_day` counts every applied execution of the
day as it settles, whatever issued it, and each fill is a test — reaching the
limit blocks the NEXT opening, also one the same price has reached, not the fill
that reached it. That is the generic rule; TradingView's intraday order cap, whose
forced close leaves the waiting orders working, stays an adapter quirk on top of it.

**Days.** `SessionDay` keys on the run's own session calendar
(`native_calendar::session_day_ordinal`), so an overnight session is one day;
`CalendarDayInTimezone` keys on the plain civil date of the spec's scheduling
timezone. Every point of a script bar takes the day of that bar's own open, so
a bar never straddles two risk days. The first test or fill of a day sets the
day's opening equity; the open is tested before its orders trade, so their
slippage and fees are that day's loss. A day's realized result is the net profit
of the trades it closed, with the results that the program booked itself
(`record_close_trade`): a finite loss extends the consecutive-loss streak, a
finite zero or gain resets it, and a non-finite result leaves it as it was. The
streak is settled when the next day opens.

**The block.** While it lasts, every opening is refused with
`MatchRejectReason::RiskLimit`, ahead of the per-opening caps. One whose size
is fixed at its call is refused there (*Placement-time admission*), also when
the block would end before its fill.
A reduction is never an opening, so exits, brackets and the margin model's own
liquidation still fill, unless `order_rules.risk_limits_stop_calls` is on.
`NativeRiskAction::FlattenAndBlock` also sends one `Flatten` for a held position
(`RequestOrigin::KernelRisk`), which trades at once, at the price of the breach. The block
is latched before that flatten is submitted, so its fill cannot re-enter the same breach.

**A close that waits.** With `order_rules.account_closes_wait` this close doesn't
trade at the price of the breach. It waits for its turn, which comes at the same
places as that of a margin call, and it has its place among the program's orders by
the same rule (*A margin call that waits*). It has no highest price. It trades the
units that are held when it is sent, and what isn't held any more at its turn opens
the other side here as well. While it waits, a second limit sends no other close and
no margin call is made, and `cancel_all()` leaves it alone. With
`looks_after_each_lot` on as well, a limit that a fill reaches on the bar's way has
its event, and sends its close, where the account looks next: at the next opening,
corner, print or close, or where the way first comes to the start of a trail.

The close of the lost days is sent as the next day begins. It takes no other order's
place: a margin call that has waited since the day before trades ahead of it, and so does
the close of another limit. With ten units held, a call for four ends four of them. The
close of ten then ends six and opens four on the other side.

**The event.** Every breach appends a `NativeRiskEvent` to the command
history, which `native_events()` returns like any other command event:

```cpp
struct NativeRiskEvent {
    uint64_t ordinal;
    RiskLimitKind kind;     // MaxDrawdown | MaxIntradayLoss
                            // MaxConsecutiveLossDays | MaxFillsPerDay
    double limit;           // the threshold in the unit it was measured in
    double observed;        // the value that reached it
    std::int64_t day_ordinal;
    MatchCursor cursor;
};
```

`NativeStrategyHost::native_risk_state()` reads the ledger back at any time:
whether openings are blocked and why, the current risk day, the fills counted
in it, the consecutive-loss streak, the running peak equity and the day's
opening equity: in the hook of that opening, what the account is worth there.

**TradingView's `strategy.risk.*` is not this model, and stays in the Pine
adapter.** The adapter never sets `risk`, for a structural
reason first: Pine's risk calls are per-bar script statements, so the adapter
learns a limit on the first script bar, after `configure_native` has fixed
and digested the spec — a begin-time declaration has nowhere to receive it.
Without the words of `order_rules` above there are these differences, too.
The adapter tests drawdown at each fill that closes units; the kernel measures at
the open, the close and behind each fill. The adapter's consecutive-loss streak settles
each exchange risk day's change in closing equity at the next risk day's open;
the kernel counts closed trades only.
A loss extends the streak; a zero or gain resets it. The intraday loss is
checked along the bar's path and closes at the adverse extreme, then refuses
every placement for the day and leaves waiting orders working (the kernel checks
at its three points, closes at that point under its own ticket and blocks
openings only); the filled-orders cap counts each filled order once, notes it when the
limit is reached, and makes one close at the next look at a pause: at market, for
everything held there ([order machine rule 22](@ref order_machine)). The cap and
both loss limits share a risk day. It starts with the run's first bar and with each one on
which `session.isfirstbar` is true: the first bar of a day, also an early one, and the first after
a comma in `session`; `U` continues the same day. On a date that the hours leave out, such as a Saturday that trades, the flag can be false all day; there each session begins by the clock. Continuous or unset sessions roll at midnight in the exchange time zone.
The kernel counts settled fills, closes at the price of the fill that reached the
cap and uses the day basis and time zone in its spec. `tests/test_adapter_risk_relower.cpp`
compares the adapter and kernel outcomes; the reasons and the corpus measurement
are in `docs/design/native-feature-parity.md` §3.6.

**For native programs only.** This is final, and it is
not a gap: `risk` is a native-host feature whose consumers are native hosts,
in C++ and in C (`PF_NATIVE_SPEC_EXT_RISK`, `strategy_native_risk_state_v1`).
ADR-0001 ("Kernel capabilities the Pine adapter does not declare") gives the
reason and `scripts/check_native_feature_rulings.py` checks it. Two examples
exercise the block: `native_trail_risk_strategy.cpp` the fill-count cap with
`BlockOpenings`, and `native_risk_limits_strategy.cpp` the money limits with
`FlattenAndBlock` — a 1 % intraday loss limit that the kernel enforces with a
flatten of its own at the breach point (1200 observed against 1000, then 1000
against 988 of the next day's opening 98800), the re-arm at the next civil
day, and the consecutive-loss-days block that ends the run's openings.

## Calculation timing

`NativeRunSpec::calculation` says what a run calculates on: a set of events,
joined with `|`. The closing calculation of a bar belongs to every set, and
`NativeCalculationTrigger::BarClose`, the default, is that one alone. The source
layer asks for more only with `calc_on_order_fills` and `calc_on_every_history_tick`.
The spec folds the block into the continuation hash only once the events or the
open-bar view are non-default.

Every calculation — including the script bar's own — is delivered through

```cpp
virtual void on_native_recalculate(const Bar& bar, const NativeDecisionContext& ctx,
                                   NativeCalculationReason reason,
                                   const native_order::ExecutionAppliedEvent* cause);
```

whose default forwards to `on_native_bar(bar, ctx)`. A host that implements
only `on_native_bar` therefore sees precisely what it saw before this field
existed. `NativeCalculationReason` is `BarClose` (the script bar's own
calculation, `cause == nullptr`), `OrderFill` (one recalculation after a fill,
which is its `cause`, or after the fills of a stop, whose last one is its `cause`;
valid only for the call), `Tick` (one
recalculation at a modeled point or an observed print) and `SubBar`, which is reserved:
a lower-timeframe sub-bar has its own hook and never arrives here.

A run asks for each event by itself:

- `BarClose`: the bar's close. Every set has it, so asking for more never removes it.
- `EachFill`: one `OrderFill` calculation behind each fill, right after its
  `on_native_applied` and before the next order is taken, wherever the fill lies: on
  the way, where the bar closes, behind the closing calculation.
- `EachStopWithFills`: one `OrderFill` calculation at each stop of the way that had
  fills, for all of them together, those on the way to it included. A stop is an
  opening, a turn, an intrabar sample, the end of a smaller bar or an observed print.
  The calculation comes at the stop's price; its cause is the last of the fills.
  Where the bar closes, the closing calculation is the one for that stop, and none
  follows it. What a calculation at a stop trades itself asks for no other one there.
  What `on_native_sub_bar` trades belongs to the next stop.
- `EachPoint`: one `Tick` calculation at each point of the way — each confirmed OHLC
  waypoint, each intrabar sample, the point where the bar ends included — and at each
  observed print, in batch and in a stream alike.
- `EachPointBeforeClose`: the same, but at the price where the bar closes the closing
  calculation is the only one. A last sub-bar that ends at another price than its chart
  bar still has its calculation there.

Two names stand for a set: `BarCloseAndFills` is `EachFill`, and `EveryModeledPoint` is
`EachFill | EachPoint`. A set has one number, whatever it was joined from. A number that
is no set is refused (`UnknownCalculationTrigger`).

A bar whose way to its high fills two orders calculates like this:

| set | calculations, in order |
|---|---|
| `BarClose` | the close |
| `EachFill` | the first fill, the second fill, the close |
| `EachStopWithFills` | the high, with the second fill as its cause, the close |
| `EachPoint` | the open, the high, the low, the end of the way, the close |
| `EachPointBeforeClose` | the open, the high, the low, the close |
| `EachFill \| EachPoint` | the open, the first fill, the second fill, the high, the low, the end of the way, the close |

### Chronology contract

At a halt:

1. Match and settle one order, the first of the round (*Native requests*).
2. Offer `on_native_applied` for its fill. This also applies to the round
   after the closing calculation.
3. With `EachFill`, one `OrderFill` recalculation at
   that fill's own cursor, right after its `on_native_applied` (for a margin call,
   after its `on_native_margin_call` as well). Then the next order is taken. The limit is
   `max_recalculations_per_point` (default 8) **per matching point**: executions a
   callback drives through `execute_current` land at the same cursor and spend the
   same budget, so a host that refills on its own fill cannot cascade without end.
   Beyond the bound the execution is still applied and still delivered to
   `on_native_applied`; only the calculation it would have driven is dropped.
   `native_recalculation_count()` and `native_recalculations_skipped()` report both
   totals.
4. Behind the last order take the account look. A margin call trades here at
   once and has its own hooks, unless calls wait for their turn. Then offer
   `on_native_print_end`. A price between two halts ends the same way before the
   walk continues.
5. With `EachStopWithFills`, if an order has filled since the last halt, one
   `OrderFill` recalculation. It spends the same budget as those of step 3, and
   there is none where the bar's way ends.
6. With `EachPoint`, one `Tick` recalculation after the point's matching
   is finished, also where the bar's way ends (not so with `EachPointBeforeClose`):
   what is sent there waits for the
   next opening, or, at market, for the round behind the closing calculation. `on_native_tick`
   stays the observation hook and still runs **before** the print is matched.

`execute_current` trades synchronously at the hook's quote, and is no turn of any
other order. Its own order has left the queue before the hooks of its fill are asked,
as at every turn. A submitted order waits for its first turn (*Native requests*).
With `activate_current_stop_limit(handle)` a C++ host says that this quote has met
the stop of a stop-limit: from then on the order is a limit and has its turn as
one. A quote that doesn't reach the stop is refused and changes nothing. One at
exactly the stop's level reaches it, also where that level lies between two ticks.

A recalculation records **no** report point. Under `NativeReportPolicy::KernelRecorded`
the equity curve still has exactly one point per script bar whatever the events are.

### Sub-bars

```cpp
virtual void on_native_sub_bar(const Bar& sub, const NativeDecisionContext& ctx);
```

fires once after each retained lower-timeframe sub-bar's whole matching path,
before the next sub-bar's. It is not a cadence: it fires whatever
`calculation` is. It requires a real lower feed
(`IntrabarPath::lower_tf`) — a synthesized path and a plain confirmed bar have
no sub-bars of their own, so it never fires for them. The decision point is
the sub-bar's last modeled point, so commands and `execute_current` are legal
and a request born there follows the ordinary birth rule.

The chart's own close can differ from the last sub-bar's close or from the last
sample. It is then no price for a program's orders, whether at market or at a
price: what stands or is sent there has its next look at the next opening, or, at
market, in the round after the closing calculation in a run that trades there. The account
still looks at the chart's close, behind its look where the last sub-bar ends, and the
closing calculation and the report keep it.

The bar begins at the first sub-bar's open, also if the chart gives another one.
The hook at the open, the orders, the margin call, the limits and the day they
count from, the bar so far and the first calculation of a run that calculates at
each point all start there. The chart's own open is no price for any of
them. It stands only in the complete bar that the callbacks receive.

With `order_rules.chart_open_and_close_trade` both are prices for a program's orders,
as in a script's run. The bar then begins at the chart's own open, with all that is
named here, and the first sub-bar's open is the next opening: what is sent at the
chart's open has its first turn there. At the chart's own close every order has a
turn ahead of the closing calculation. The bar jumps to each of the two, so an order
whose price it passes on the jump trades at the chart's price. A margin call that
waits has its turn behind the closing calculation, not ahead of it.

### The bar so far, and the open-bar view

```cpp
std::optional<Bar> current_partial_bar() const;   // non-virtual
```

answers the lookahead-free bar so far: the open of this script bar's first
modeled point, the running high/low, and the close at the last path point the
walk has consumed. A discrete point — the open of the bar or of a sub-bar, a
sample of a `DistributionSamples` magnifier, an observed print of a stream — is
folded before its callbacks run, so there the bar so far closes at the cursor.
A fill inside a segment (a trigger crossed between two path points) happens
before the walk reaches the segment's destination: its `on_native_applied` and
`OrderFill` calculation read a bar that still ends at the segment's origin. It
never runs ahead of the cursor, and it does not yet hold the fill price. The
calculation for the fills of a stop reads the bar with that stop in it.
`volume` accrues only activity actually consumed —
the completed lower-timeframe sub-bars of an intrabar path, or the observed
prints of a stream — and stays 0 for a modeled path that carries no intrabar
volume of its own. It is valid in the bar-open, applied, tick, sub-bar and
recalculation callbacks, and is `nullopt` outside a path walk, including in the
bar's own close calculation, where the host already holds the complete bar.

This matters because the mid-bar callbacks are handed the **complete** script
bar: `on_native_bar_open` receives the whole bar by default, and so does every
`OrderFill` / batch `Tick` recalculation. That is deliberate — a host that
schedules against the bar's own high/low needs it, and the adapter relies on
it — but it is lookahead. `current_partial_bar()` is the answer for a host
that must not see it.

`NativeRunSpec::open_bar_view` masks exactly one callback:
`NativeOpenBarView::OpenOnly` hands `on_native_bar_open` (and `current_bar_`
while it runs) `H = L = C = open` and volume 0. `Complete` (default) is
unchanged. The mask is presentation only: the complete bar is restored before
the open match, so matching, fills, excursions and every later callback are
byte-for-byte what `Complete` books.

### What stays in the source layer

The Pine order link records each settlement as it happens. For a batch
strategy with `calc_on_order_fills`, the order machine calls the script at
the halt. A script's whole bar is walked inside the driver's closing calculation,
so none of its orders stands in the driver's own rounds. The spec of the run says
what the script's walk does: `EachStopWithFills` with `calc_on_order_fills`,
`EachPointBeforeClose` with `calc_on_every_history_tick`, and `AfterCalculation` with
`process_orders_on_close`. A program that takes it over calculates and trades like
the script. `native_recalculation_count()` counts the script's calculations behind
fills. A native `OrderFill` callback can only come for an order that the host has
traded at once by itself, and the script isn't calculated for it.

#### One walk for every order

One walk along the bar's way matches a script's orders and a program's requests.
The order machine
finds the next crossing in `next` (`src/order_machine.cpp:6367-6369`). How a
script's trail starts, rides its best price and trades is rule 12 of
`docs/order-machine.md`. A touch reaches a `Stop`, and a touch reaches the stop of
a trail. That holds for a script's trail without a distance, too: TradingView books
the touch at the open in every recorded trade of that shape (the private test
`test_zero_trail_sibling_stop`). The trail of a native request rides its best price
then: only a price beyond it trades.

A native host supplies the computed level, and by default the matcher works
with it as it is. For example, on a 0.25 tick a sell stop at 98.125 works at
98.125. If the price crosses the stop, the default fill starts there. If the next
bar instead opens below it at 97.80, the default fill starts at 97.80. In either
case the kernel then subtracts the sell order's slippage in ticks.
A host that wants its prices on the tick declares `price_grid`. With
`QuantizeFillsAndTriggers` and `Directional` the same stop works and fills at
98.00, and the opening fills at 97.75.

## One physical book

There is one engine lot/account book. Native matching inspects settlement,
admits openings against the frozen spec, then commits once. Fees are quoted
on that execution (percent of its notional, cash per unit, or one cash
ticket per execution). The kernel applies slippage after the price grid, where
the run has one. Native account rows follow lots, remaining entry costs,
and realized balance at the matching coordinate.

A C++ host can book a result of its own, `trade.pnl`, with
`record_close_trade(trade)`, without spending a lot. The next order is sized,
tested and limited with the new equity.

## Reading the run back

Every query below is a `const` member of `NativeStrategyHost` that copies
owning values out: a row already returned is never invalidated by a later
command or by the reset of the next run. Each has a C spelling unless the row
says otherwise, and the C spellings are in
`<pineforge/native_c_api.h>` (see *Driving the kernel from C*). A C spelling
marked partial carries a subset of the C++ record; the 1.0 C boundary table
there lists what it leaves out.

| query | answers | C spelling |
|---|---|---|
| `native_state()` | `NativeStateView` `native_host.hpp:254`: the lifecycle `kind`, the staged `spec`, the `phase`, the `completion`, the durable `failure`, the consumed high water and the decision floor | `strategy_native_state_v1` (partial: no staged spec, no failure context) |
| `physical_position()` | `NativePhysicalPosition` `native_host.hpp:268`: `signed_units`, `average_price`, `lot_count` | `strategy_native_position_v1` |
| `native_open_lots(mark)` | one `NativeOpenLot` `native_host.hpp:301` per open physical lot, oldest first, marked at `mark` | `strategy_native_open_lot_count_v1` / `_get_v1` |
| `native_marked_equity(mark)` | the account's marked equity at `mark` | `strategy_native_marked_equity_v1` |
| `native_working_requests()` | one `NativeWorkingRequest` `native_host.hpp:588` per live request: its `definition`, its `remaining` and its `trigger_state` | `strategy_native_working_len_v1` / `_get_v1` (partial: part of the definition) |
| `trail_state(handle)` | `NativeTrailState` `native_host.hpp:576`: `activated`, `best_price`, `current_level`, `activation_ordinal`; `nullopt` when the handle is not a live trail | `strategy_native_trail_state_v1` |
| `native_events(after)` | `NativeMarketEvent` `native_host.hpp:363` rows: a `NativeEventKind` `native_host.hpp:353` (`Command`, `Driver`, `Account`) and exactly one of `command`, `driver` (`NativeDriverPoint` `market_driver.hpp:100`) or `account` (`NativeAccountObservation` `native_host.hpp:344`) — the rows the run's `event_retention` keeps (*What a run keeps of its events*) | `strategy_native_events_v1` (partial: each kind's documented fields) |
| `native_event_window_start()` | the oldest ordinal a read can still return: every command event at or above it is retained; 1 while nothing was dropped | `strategy_native_event_window_v1` |
| `native_events_dropped(kind)` | how many events of one kind the window let go before the host read them; 0 for every kind under Full | `strategy_native_events_dropped_v1` |
| `current_execution_point()` | `NativeCurrentPointView` `native_host.hpp:564`: the active callback's decision context, its price, the `NativeCurrentQuoteKind` `native_host.hpp:444` and the ordinal the quote came from; `nullopt` outside a decision point | `pf_native_decision_v1::price` / `::quote_kind` (partial: no quote origin) |
| `native_risk_state()` | `NativeRiskState` `native_host.hpp:549`: whether openings are blocked and why, the risk day, the fills counted in it, the loss-day streak, the peak equity and the day's opening equity | `strategy_native_risk_state_v1` |
| `native_liquidation_price()` | the solved level `L`, or `nullopt` | `strategy_native_liquidation_price_v1` |
| `native_aggregates_input_bars()` | whether the run's script bars are buckets the kernel gathers from its input bars: `native_calendar::pairing_aggregates` of the pairing it resolved for the spec's two timeframes; false on a chart-timeframe run | none — a C host names both timeframes in its own spec |
| `current_partial_bar()` | the lookahead-free bar so far, through the last path point consumed | `strategy_native_partial_bar_v1` |
| `native_series_bar(i)` | the latest delivered bucket of subscription `i` | `strategy_native_series_bar_v1` |
| `native_recalculation_count()` / `native_recalculations_skipped()` | the calculations the cadence drove and the ones its per-point bound dropped | `strategy_native_recalculations_v1` |
| `native_decision_floor()` (`native_host.hpp:1337`) | the run's monotonic decision floor in epoch ms — the same value `NativeStateView::decision_floor_ms` carries, and the lower bound every request's birth is compared against | `pf_native_state_v1::decision_floor_ms` |
| `native_consumed_high_water()` (`native_host.hpp:1342`) | the highest `run_number` this host has consumed. It lives **outside** per-run reset, so the next configure on the same host needs a strictly larger number; a fresh host reads 0 | `pf_native_state_v1::consumed_high_water` |
| `native_continuation_hash()` | the consumer's continuation identity: a fold of its live state (*What the continuation and the broker-state hash fold*), the timezone folded by its content, so the same spec over the same bars and zone rules answers the same value on every host | `strategy_native_continuation_hash_v1` |
| `native_sized_units(sized, price, equity, fx)` | the kernel's own `Sized` resolution as a pure query | `strategy_native_sized_units_v1` |
| `inspect_current_execution(cmd)` | `NativeCurrentExecutionPreview`, with a `NativeCurrentRefusal` `native_host.hpp:604` when the command cannot be consumed here | none: `strategy_native_execute_current_v1` applies the command and is no preview |

**Reading a failure.** `native_state().failure` is a `NativeFailure`
(`native_host.hpp:209`): a `NativeFailureCode`, the `NativeFailureOperation`
it happened in, an optional ordinal and discriminator, and an
allocation-free `context`. The context is a tagged union chosen by
`NativeFailureContextKind` (`native_host.hpp:97`), and which of its three
in-run facts is populated is answered by three `constexpr` predicates rather
than by reading the tag yourself:
`native_failure_has_cause` (`native_host.hpp:145`),
`native_failure_has_recipient` (`native_host.hpp:149`) and
`native_failure_has_cursor` (`native_host.hpp:153`) — each taking either the
kind or the whole context. `native_failure_context_in_run`
(`native_host.hpp:179`) builds one; `native_failed_run_identity` reads back
the `RunIdentity` the failed spec carried, and a foreign run is dropped
rather than relabelled. Failure copy and move do not allocate.
`last_error()` is presentation text beside it, never the authority.

**Callback contexts.** The bar callbacks receive
`NativeDecisionContext` (`market_driver.hpp:123`): the point's
`NativeCoordinate` (`market_driver.hpp:72` — ordinal, the script-bar
`interval_index`, the named input-slot `input_interval_index`, the interval
stamps, the effective time, the `NativePathPhase` and the
`NativeCompletionKind`),
the decision floor, both calendar intervals, and the script bar's
session-day facts (the kernel session-day integration): `in_session` (`market_driver.hpp:164`),
`opens_session_day`, `closes_session_day` and
`closes_session_day_open_ended`. They read the run's own calendar and
session day, the cycle that rolls at the session's first window start: an
overnight session is one day across local midnight, and the night before a
weekend ends its day, though the limits and a daily series count it under
Monday's date. Each bar is read at its label, or at its interval's first
eligible instant when that is later (a bar opening in a declared break),
and so is the bar before or after it: the one the run holds (its batch input
or stream warmup, live the last bar that came), otherwise the calendar's
previous or next eligible input slot, across declared breaks. A run's first bar
opens its day and a batch's final bar closes it; the open-ended close reads the
calendar at that final bar instead, for a host whose last input is still
forming; a D/W/M bar holds whole days, so all four are true. Every callback of
one script bar carries the same four, fills and fill recalculations included,
and a C host reads the first three from `pf_native_decision_v1`'s session bytes
(`native_c_api.h:1603`). The kernel resolves each session day once through
`native_calendar::session_day_at` (`native_calendar.hpp:587`), which a host
may call too. The private test `test_native_session_day_facts` holds them against
recordings of TradingView's flags. The context is a presentation snapshot,
read by const reference while the callback runs: writing to a copy cannot move
the floor, the matching time or the after-calculation coordinate, and the
session-day facts fold into no digest. `on_native_input` receives
`NativeInputContext` (`native_host.hpp:688`) instead — the two intervals, the
input index and whether this input completes the script interval — and
`on_native_tick` receives `NativeTickContext` (`native_host.hpp:700`), the
decision context plus the print's sequence, where zero keeps the public
`TradeTick` sentinel meaning "the provider supplied none".

**Cohorts.** A cohort is a host-built roster of openings a later close binds
to: `cohort_open()` answers a `native_order::CohortHandle`, `cohort_add`
(`native_host.hpp:1239`) enrolls one accepted opening's handle,
`cohort_remove` (`native_host.hpp:1242`) takes it back off, and a request with
`owner = native_order::BindCohort{cohort}` closes what the roster holds at
the match. A close on a roster stands until it has traded its units, its group
has ended it, or the program ends it, also while nothing of the roster is held:
the program can add an opening at any time. Its trail then keeps its start and
its best price, and the next lot comes under it at the trail's next turn. While
nothing of the roster is held, no price counts for its trail, neither for its
start nor for its best price. On a bar's way the price at which the next lot opens
does not count for the best price either. The first one that does is that of the
next order that has its turn farther on that way, or else the one where that
stretch ends. A lot bought at a corner counts the corner's price, for the next
stretch begins there, and one bought at a bar's opening counts the opening: each
once the orders there have had their turns, if the lot is still held then. One bought
at the close counts the next opening first. In a run fed by prints the print at
which the lot opens counts.
The C spellings are `strategy_native_cohort_open_v1` / `_add_v1` /
`_remove_v1`. A C host closes a roster with `PF_NATIVE_INTENT_HOST_SIZED` and
`PF_NATIVE_OWNER_BIND_COHORT`, and `pf_native_callbacks_v1::on_close_units`
answers the units at the match. To name the live lots when the order is sent,
use `PF_NATIVE_OWNER_BIND_OPENING` or `PF_NATIVE_OWNER_BIND_OPENINGS`. The C
example in `tests/test_native_c_api.c` reads the cycle from the open lot.

An order stays on its roster after it ends, until you remove it. A replacement
and its original handle name the same member. All rosters share
`CacheDefaults::NativeWindows::order_cache_bytes`. If they outgrow it, the run
keeps their counts and roots in its ordered scratch table. Add and remove
receipts use `request_window_bytes` for the newest rows and read back older
rows from scratch. `Full` and `Commands` keep their history; `Window` retires
each receipt after folding it.

In C++, `WorkingRequestCore::cohort_lookup()` walks every handle in order,
including empty rosters. `cohort_origins(handle)` reads the members of one, as
canonical handles in incarnation order. `cohort_receipt_view()` reads the
retained receipts in command order, by iteration or by index relative to
`cohort_receipt_base()`. These views read values on demand and build no list.
A read from scratch that fails throws.

### What a run keeps of its events {#native_engine_event_retention}

`NativeRunSpec::event_retention` (`NativeEventRetention`, the bounded event journal)
chooses what `native_events()` can still return. It is reporting: no fill, no
decision and no value the continuation folds depends on it, except that the
spec digest folds a retention other than the default.

| retention | what the kernel keeps | memory |
|---|---|---|
| `Window` (the default) | the command journal, only until the host has read it; no driver point, no account row | O(live + replaces) |
| `Commands` | the whole command journal and every account row; no driver point | O(run) |
| `Full` | the whole command journal, every driver point and every account row — the record every run kept before the field existed | O(run) |

Under `Window` a host that polls says what it has read:
`native_acknowledge_events(through_ordinal)` records that every event through
that ordinal is consumed, and the kernel drops the acknowledged command events
at the next script-bar boundary, keeping every one above it. Until a host
acknowledges, the kernel treats it as served by its callbacks alone and closes
its window at every script-bar end, so a polling host acknowledges `0` from
`on_native_run_begin` ("nothing read yet") and then its cursor as it reads.
An acknowledgement is never lowered by a later, smaller one; one above the
event high water acknowledges the high water, never an event that has not
happened; and before a run begins, or once it has ended, it records nothing.
`Full` and `Commands` keep the whole journal whatever is acknowledged.
`native_event_window_start()` answers the oldest ordinal a read can still
return, and `native_events(after)` for an `after` below it starts there.
A reader of `native_order_events()` has a mark of its own. Once it has called
`native_acknowledge_order_events()`, no row above that mark goes, whatever the
host acknowledges. A reader that stops there lets the journal grow.

The kernel never drops an event its own live state still reads. A queued
applied notification (and the margin receipt it carries) pins the window at
its execution, a standing order awaiting its size pins it at the head of
its deferred group-adjustment chain (a child waiting for its parent has none),
and the rest of what the journal used to answer is state now: a request's
replace-chain root is `RequestDefinition::root` (`native_order.hpp:820`) and
the order core's chain index, which is all a cohort command reads about a
request that is no longer working; a trail's arm ordinal
(`NativeTrailState::activation_ordinal`) is its tracking state's
(`TrailTrack` `native_order.hpp:727`); and a group-effect receipt whose outcome
event was dropped stands on its own record. A host that wants the whole run
after it has ended asks for `Full` (or `Commands`); the Pine host uses
`Window` and acknowledges each applied event by its ordinal. A script bar that ends
with more than 1,024 rows in the journal, or with a row in its work file, acknowledges
them all. So the journal of a converted strategy never holds more than 1,024 rows and
those of one bar, and its work file those of one bar, however many orders it places.

`WorkingRequestCore::issued_incarnations()` returns a borrowed `IssuedView`
instead of a reference to a vector. `size()` counts all the disjoint ranges
in issuance order. Read `view[i]` or, on a nonempty view, `view.front()` or
`view.back()` for a copy of the inclusive `(first, last)` pair. A reprice
that keeps its handle spends a number on priority only, leaving a gap.
Retiring journal events does not remove issued handles. Use the view
before the next mutation or release of the run's results.

`capacity()` counts resident range slots, so `size()` can exceed it. The
open range and the newest completed ranges share `CacheDefaults::id_window_bytes`
(64 KiB). Up to 4,096 ranges fit without scratch I/O for this index. Beyond
that, the core writes older ranges to run scratch in batches. Indexed reads
of those ranges can read scratch; the continuation digest needs only the
open range and the running digest of completed ranges.

A C host spells the retention in `pf_native_run_spec_ext_v1`'s fifth layout
(below). A C caller that does not send it — `strategy_configure_native_v1`,
any earlier layout, a clear bit — keeps `Full`, the record its layout was
published with.

`tests/test_native_event_retention.cpp` (kernel-only) holds the readbacks to a
`Full` record pinned before the window existed, row for row, over randomized
books; pins every acknowledgement edge above; and runs the same books with the
window closing at every driver point (a test switch), booking the trades
`Full` books. `tests/test_native_journal_window.cpp` holds the chain index to
a journal oracle and a live deferred chain to its pin.

## Reporting for native hosts

`fill_report` publishes closed trades, diagnostics, an equity curve and the
metrics derived from it. The curve is **host-owned by default**: nothing in
the kernel records a point, so a bare `NativeStrategyHost` that leaves
`report_policy` at `HostRecorded` reports `equity_curve_len == 0`, and every
metric *derived from that curve* (`pf_equity_stats_t`: its drawdown, run-up,
Sharpe/Sortino, CAGR, time in market) degenerates over the empty series. A
host that marks its own equity keeps this default and owns the whole series.
It adds a point with `record_equity_point`, the account at this bar's close, or
with `store_equity_point`, a point of its own numbers, and changes one with
`last_equity_point` or `replace_equity_point`. The curve itself,
`equity_curve_`, reads like a list of points and can't be written. Where a
function needs a vector, take
`const std::vector<pf_equity_point_t>& points = equity_curve_;` anew for each
question: the newest points come into that vector only when somebody asks.

**The scalar extremes are not part of that bargain.** `max_drawdown_`,
`max_runup_` and `max_contracts_held_all_` / `_long_` / `_short_` — read back
through `max_drawdown_percent()`, `max_runup_percent()` and the contracts
held accessors — are a property of the RUN: what it drew down, what it ran up,
the most it ever held. The kernel takes the first two (`fold_closing_equity`)
at every script calculation, at the bar's close, under `HostRecorded` and
`KernelRecorded`; under `KernelRecordedAtHostMarks` it takes them at the host's
marks instead. A `HostRecorded` host reads them truthfully without asking the
kernel to record a curve. Where the kernel records the curve, they are worked out
from its points when somebody reads them. Read them like a number:
`const double drop = max_drawdown_;`. They can't be set, and where a template has
to guess the type, write `double(max_drawdown_)`. The same holds for
`max_equity_`, `min_equity_`, `max_drawdown_pct_`, `max_runup_pct_` and the counts
`win_trades_count_`, `loss_trades_count_` and `eventrades_count_`.
What stays policy-scoped is the recording: the curve
point, and with it every `pf_equity_stats_t` figure. Position peaks count the
size held after each fill, even if another fill reduces it before the next
calculation; only under `KernelRecordedAtHostMarks`, and there only without
`report_every_look`, do they count the size held at the host's marks alone.

The equity of that look is the initial capital, the closed trades' net profit
and the open profit at the bar's close before fees; an entry's fee counts with
its close. A new peak starts the run-up anew, and what comes and goes inside a
bar is in neither figure. The accessors state both as parts of the initial
capital. The report's `max_equity_drawdown_pct` is a part of the peak its
largest drop fell from, its `max_equity_runup_pct` of the low its largest rise
left; over a base that is not positive neither is a number.

Two settings of the run change what is measured, whoever records the curve:

- `report_every_look`: the equity is also measured at every price the run looks
  at and behind every fill. Ten units bought at 100, in a bar that falls to 90
  and closes at 100, make a drawdown of 100 instead of 0. The curve keeps its
  points; the report takes both extremes from the run, even without a curve.
  The largest position counts every fill, also under `KernelRecordedAtHostMarks`.
  There each point that the host marks is measured too, with this setting or
  without it.
- `report_entry_fee_when_paid`: an entry's fee counts from the moment it is
  paid. Behind a purchase with a fee of 10 the equity is 9,990 of 10,000, and
  the net profit, the gross loss and the commission take in the fees of a
  position still held.

`NativeReportPolicy::KernelRecorded` asks the consumer to record instead. Once
per script calculation — after the callback returns, and after the
`AfterCalculation` close when that mode is on — it appends one point labelled
with the **script interval's open**, at the same instant as that calculation's
extremes fold, so the curve is identical with and without an intrabar path and
a re-walk of it reproduces the scalars above bit for bit. The result is one
point per script bar, a finite drawdown/run-up walk, and metrics computed over
a real series. The re-walk starts at the first point, the scalars at the capital.

A converted script's report is measured the way TradingView does it: its layer
sets both, and the point holds the equity right after the bar's last fill.

The per-bar **broker-state hash** is a row of that same report, so
`KernelRecorded` records it too. It stays behind the recording switch it
always had — `set_broker_state_hash_recording(true)`
(`native_host.hpp:2581`; C: `strategy_set_broker_state_hash_recording`), off by
default, set while no run is active — because each row is a full
`broker_state_hash()` over the lots and the closed rows (since v19 a row costs
the live state, not the run's length: the closed rows enter through a running
digest). With the switch on,
one row follows each point, after the extremes that point just folded
(`record_script_report_point`, `native_execution_consumer.cpp:12929-12957`), so

```text
broker_state_hash_len == equity_curve_len == script_bars_processed
```

on a completed run in batch and across a stream's warmup and realtime legs
alike. A Failed or Aborted run may expose only a recorded prefix, whose last
row need not equal the final scalar. That length identity is the only part of
the array that holds across drivings.

**What a row is, and what it is for.** A row is the run's *continuation
identity* at that bar, not its trade outcome. `broker_state_hash()` is
`broker_state_hash_from_execution_hash(continuation_hash())`, so a row folds
the kernel's broker state — the lots, the realized sums, the equity extremes,
the closed rows — and, ahead of it, the state a resume would continue from.
`NativeRunPhase` (`Batch` / `Warmup` / `Realtime`, readable as
`native_state().phase`) is folded into that continuation **on purpose**: a
consumer mid-warmup and a consumer mid-realtime are not interchangeable
continuations, which is exactly what `native_continuation_hash()` is for and
why `stream_state_hash()` leads with this value. So the array is a replay
check **within one driving mode** and deliberately not across modes:

- *Same driving.* Two runs driven the same way over the same bars record the
  same rows, and the row after bar *k* equals the last row of a run driven the
  same way that ended at bar *k*. That prefix closure — in a batch, and in a
  stream at any warmup split — is what makes the array a replay check.
- *Different driving.* The same bars booking the same trades record
  **different** rows under `run()`, under `stream_begin(warmup=1)` +
  `stream_push_bar` and under `stream_begin(warmup=all)`, differing from index
  0. Two streams do not promise identical warmup rows once subscriptions are declared: each
  subscription carries its own delivery cursor and warmup boundary. Compare outcomes
  through the native twin; continuation rows remain a within-driving replay check.
- *The broker half alone is driving-mode invariant.* Factor the continuation
  out — `broker_state_hash_from_execution_hash(fixed)`, protected on
  `NativeStrategyHost` — and the remaining fold is identical at every bar in every
  driving. The divergence is the continuation and nothing else.

**The batch↔stream oracle is the outcome, not the hash.** What pins that a
stream books what a batch books is the outcome twin: `tests/test_streaming_l4d.cpp` compares trade count, position, equity and
each closed row's identity, prices and size. For the Pine adapter,
`scripts/check_corpus_parity.sh` holds every validation-corpus probe's batch
trades to a pinned baseline; it drives no stream.
Both directions of the row contract are pinned in
`tests/test_native_report_truth.cpp`.

Recording is reporting — the switch is not continuation state and no row is
ever read back, so a run records the same trades, curve, continuation and
broker state with it on or off. Under `HostRecorded` the report is the host's
and the kernel appends nothing; a C++ host that records its own report
appends its own rows.

`NativeReportPolicy::KernelRecordedAtHostMarks` records the very same series
at the points the host marks, for a host whose report cadence is not one point
per calculation. The consumer never records on its own initiative under it:
the host calls `mark_native_report_point(report_ts)` from inside its own
callback, naming the label the point carries. The kernel performs the extremes
fold and curve append, and counts the position held at that moment for the
largest position. A size held only between two marks does not count, and a run
without a mark answers 0; with `report_every_look` every fill counts and needs
no mark. The call returns `true` when it appends; it returns
`false` and changes nothing outside a running `KernelRecordedAtHostMarks` run.
C: `PF_NATIVE_REPORT_KERNEL_RECORDED_AT_HOST_MARKS` and
`strategy_native_mark_report_point_v1`, which answers `PF_NATIVE_E_STATE` there.
The Pine adapter is one marking host, with `report_every_look` — its report has
one point per published *source* slot, and its largest position counts every fill.
A `calc_on_order_fills` re-entry does not add
another point. The adapter marks the bar after its closing orders settle,
before it takes the broker-state hash. A suppressed probe tail advances
source history and marks without running generated code.
Under this policy the kernel owns what a report point is and the
host owns only when. The marking host also appends its own broker-state hash
row — the adapter's row has to follow a continuation snapshot only it can
name — so the kernel appends none under this policy.

`report_open_position_at_end` (`KernelRecorded` only) adds the rows a close of
the still-open position at the last bar's close would record, its fee included
— one per physical lot, through the same row builder every full close uses,
with `open_at_end` set — and the totals count them. The mark is the raw close
on its nearest tick with **no slippage**: slippage models a market order's fill
uncertainty, and this row is a mark, not an order. It is reporting only. The
live position, the pending orders, the realized sums, the equity curve and the
broker state are left exactly as the run left them; the rows appear in
`fill_report` and in `report_trade_count()` / `get_report_trade()`, never in
`closed_trade_count()` / `closed_trade()`.

The rows come from one generic producer inside the consumer, which appends a
mark-to-market row per open lot and answers the summed net row P&L. That
producer is policy-free: it does not choose when to mark, what to clear first,
or whether anything downstream of the rows is re-derived from them. The
terminal rows use the final close even when the curve ends at a fill.
The Pine host uses the same producer and says that its rows stand beside the
totals, with the one fee that is paid, the entry's, while
`KernelRecorded` keeps the plain run-end behaviour described above. The two
shapes are measured against each other in
`docs/design/native-feature-parity.md` §3.7.

The policy and the open-position row are opt-in and fold into the continuation
hash only under `KernelRecorded` — the one policy under which the consumer
decides, on its own, to act between two points of a run. `HostRecorded` and
`KernelRecordedAtHostMarks` fold nothing, so a spec that does not hand the
kernel its cadence keeps the continuation identity it had before these fields
existed. `report_every_look` and `report_entry_fee_when_paid` each fold when
they are `true`, but never under `KernelRecordedAtHostMarks`.
Recording does move the broker-state hash, because the equity
extremes it folds are durable engine state.

Per-trade reads: `closed_trade_count()` / `closed_trade(i)` return the closed
rows this run booked; `report_trade_count()` / `get_report_trade(i)` span those
rows followed by the range-end rows, in the order `fill_report` lays them out.
`closed_trade(i)`, `get_trade(i)` and `get_report_trade(i)` return owning row
values by copy, including closed rows paged out of resident storage; a
range-end row counts in the report space only. A C++ host can read every
`Trade` field from the returned value. Pinned by `closed_rows_by_index` in
`tests/test_native_report_truth.cpp`.

Unless the host owns its lots' excursions, a row's `max_runup` and
`max_drawdown` begin with the price the trade was booked at, and its entry fee
counts from there on. A trade that was never behind that price shows its whole
entry fee as its `max_drawdown`, and one that never gained more than the fee
shows a `max_runup` of 0. A row for some of a lot's units takes their share of
the fee. Pinned by `fees` in `tests/test_entry_fill_excursion.cpp`.

### Why a row closed

Every closed row carries the cause its closer recorded:
`execution::CloseCause` (`execution.hpp:32`) — `Unspecified`, `Script`,
`Bracket`, `Liquidation`, `RiskLimit`, `FillCap`, `RangeEnd`. A
kernel-originated close states it through the settling fill, which is how a
bare host's own rows get theirs: the margin model's liquidation books
`Liquidation` and a `FlattenAndBlock` risk breach books `RiskLimit`, both
under the ticket the model or the run named. A host running its own forced
close states the cause on the row it produced.

`closed_trade_close_cause(i)` (`native_host.hpp:2321`) is the C++ read and
`strategy_closed_trade_close_cause` (`pineforge.h:1696`) the C one, with the
same numbering: `-1` for a bad index or a NULL handle, `0` UNKNOWN, `1`
SCRIPT, `2` BRACKET, `3` MARGIN_CALL, `4` INTRADAY_LOSS_CAP, `5`
INTRADAY_FILL_CAP, `6` RANGE_END. A row closed at the end of the run
(`open_at_end`) always answers `6`, ahead of every other cause. The ticket a
row was booked under is `strategy_closed_trade_entry_id` /
`_exit_id` / `_exit_comment` (`pineforge.h:1615-1629`), which index exactly the
rows of `fill_report`'s trade array and take any handle this engine produces
— including a `pf_strategy_t` from `strategy_native_host_create_v1`, which is
how a C host reads back the machine's numbered margin call.

### Folding host state into the broker-state hash

`broker_state_hash()` folds the kernel's own broker state: the execution
continuation, the position and its lots, the realized sums, the equity
extremes, the closed rows. A host whose next decision also depends on state
the kernel does not own — a regime, a counter, a model — folds that state in
through one generic hook, so a replay that diverges there diverges in the
hash:

```cpp
struct RegimeHost : pineforge::NativeStrategyHost {
    std::int64_t regime = 0;
    void hash_host_extension(pineforge::BrokerStateHashSink& sink) const override {
        sink.s("regime-host/v1");   // your own domain tag first
        sink.i(regime);             // then each durable value, in a fixed order
    }
    // on_native_bar(...) reads and moves `regime`
};
```

- `hash_host_extension` (`native_host.hpp:1419`, a protected virtual) is called
  exactly once per hash, last, after the kernel's
  fold. What it writes is part of the scalar `broker_state_hash()`, of every
  per-bar row a `KernelRecorded` run records, and of `stream_state_hash()`.
- `BrokerStateHashSink` (`engine.hpp:1016`) is a complete public type: FNV-1a
  over a canonical byte spelling — `d` (a double; `-0.0` folds as `0.0`, every
  NaN as one quiet NaN), `i`, `u`, `b`, `s` (length, then bytes), `bytes`.
- An override **replaces** the default. A host that overrides nothing folds
  the marker `"source:none"`, exactly the bytes it folded before the hook
  existed; call `NativeStrategyHost::hash_host_extension(sink)` first to keep the
  marker and append to it.
- The extension is input to the hash only. It moves no fill and is not part
  of `native_continuation_hash()`: two hosts that trade identically keep
  identical trades and continuations however their own folded state differs.
- `hash_source_extension` is the deprecated spelling of the same seam, from
  before a bare host could extend the fold. The generic default forwards to
  it, so a subclass still written against it compiles and hashes unchanged;
  new hosts override `hash_host_extension`. The Pine adapter folds its own
  state through the generic hook like any other host.
- A C host folds its own durable state through
  `pf_native_callbacks_v1::on_hash_extension`, the C route of
  `hash_host_extension`: it answers a 64-bit digest of that state, which the
  kernel folds after its own bytes with a domain tag, in every per-bar row, the
  final and the stream hash. Without it the C host's broker-state hash is the
  kernel's own fold. The per-bar rows need no hook and are available to a C
  host as described above.

### What the continuation and the broker-state hash fold

Both digests fold **state**, not history. The current domains are
`native-consumer/v14` and `pineforge-broker-state/v22`. A run fed by prints walks
its quiet intervals from the last accepted input and folds no cursor of its own
for them. The optional calculation schedule assigns no bar keys to those intervals.

- `native_continuation_hash()` folds what a resume continues from: the three
  semantic versions; the lifecycle and its phase; the bound session, the
  decision floor and the callback context; the current execution frame and the
  queued notifications; the driver's cursors, its script and forming bars and
  its statistics; the declared series' cursors and an auxiliary feed's
  appended rows (their count and digest); the applied spec as one digest,
  taken once per spec and run generation (beside it a `quiet_interval_bars` of
  `false` in a run fed by prints, and an `account_fx_at_bar_open` of `false`
  in a run with an FX curve), and the
  calculation-timing, margin
  and risk state a spec opts into; the live request table and the cohort
  rosters; and the order core's two counters, its last committed ordinal and
  incarnation. The spec's digest leaves out the days of `session_holidays` and
  `session_corrections`: each of them folds once a bar of a later trading day,
  by the usual hours, has come. So a live run that learns of a day off or of a
  short day when its bars stay away can go on with that day on its list.
  What the core carries forward
  beyond its live tables folds as three running digests, each record folded
  once when it commits: the group-effect receipts, the cohort receipts, and a
  compact record of every committed event — its kind and reason — which keeps
  visible a difference that leaves no other trace, such as a Cancelled
  receipt's reason (the host's own cancel against an owner's). The command
  history, the driver log and the account log are **not** folded: they are
  readbacks of how the run got there. What the journal window made state
  folds where it exists: the order core's chain index — each
  replace successor's root, once, at the replace — a trail's arm ordinal in
  its tracking state. The acknowledgement and
  the event high waters are readback bookkeeping and fold nowhere. So equal state answers an equal value,
  two command histories that reach one state answer one value, and a read costs
  the live state whatever the run's length. A cohort roster is live state as
  its host keeps it: every member folds at every read, so an origin the host
  leaves on its roster after nothing can bind it any more — its request chain
  no longer works and no lot it opened is still open — costs every later read.
  Take such an origin off with `cohort_remove`. The fold takes one
  multiply-xorshift per 64-bit word; a string folds as its length, then its
  bytes eight at a time. `native_run_spec_digest(spec)` keeps its byte-wise
  FNV-1a and its values.
- `broker_state_hash()` folds that continuation, the position and its lots,
  the realized sums and the equity extremes as before, and the closed rows as
  their count and a running digest of each row's entry and exit time, entry
  and exit price, quantity and P&L, folded once per row. A row is **final**
  once the applied notification of the execution that booked it has
  returned; the host may amend it inside that notification, and a read before
  then folds the row without freezing it. A host that changes a final row
  names the first row it changed through
  `NativeStrategyHost::native_closed_rows_amended(first_row)` before the next
  read, and the rows fold again from there. Another profit, named or not, changes the
  report, which adds up its rows; the account keeps what its fills have booked.
  Rows removed from the end need no
  name: the kernel only appends, so a read over fewer rows, or a booking below
  the final mark, forgets them. Debug builds re-fold every digested row at each
  run's end and abort on a final row changed without a name. A C host never
  writes a closed row and has nothing to name.
- `stream_state_hash()` leads with fingerprint version 20 and the
  broker-state hash above.
- The continuation a run's final `broker_state_hash()` folds is latched at
  the last script point. A host's own latch takes the value at once. At a
  point the kernel records (`KernelRecorded`) the fold's words are kept, and
  the first `broker_state_hash()` works the value out: it is the point's,
  whenever it is asked for.

The witness is `tests/test_native_state_continuation.cpp` (kernel-only):
every folded member moves the value and restoring it restores the value; two
histories, one state, one value; the Cancelled reason still differs; per-bar
recorded broker hashes cost linear time; and the closed-row finality rule.

## Calendar, session, timeframes, warmup

Timestamps are **Unix milliseconds**. Prices must be finite and, by default,
positive, volume finite and nonnegative; the refusal names the bar and the price
(`bar[3].low must be positive`). `BatchStructuralBars` also takes zero and
negative prices and NaN volume (warmup, confirmed bars, the smaller bars, a
declared finer feed, ticks).
Live bars still require high ≥ max(open, close), low ≤ min(open, close),
strictly increasing non-overlapping input slots, and a canonical slot label
(`interval.open_ms` or the scheduled clipped `eligible_open_ms`). With explicit
units, rounding or slippage can also produce a fill price of zero or less.

Every feed's prices must be finite, and the other two demands depend on the
feed:

| Feed | Finite prices | `high` and `low` around `open` and `close` | Prices above zero |
| --- | --- | --- | --- |
| the chart's bars, and the retained lower bars of its intrabar path | yes | yes | yes, unless `legacy_tolerance` relaxes it |
| a finer feed: `auxiliary_feed`, `append_auxiliary_bars` | yes | yes | yes, unless `BatchStructuralBars` is set |
| a series' own `authoritative_bars`, at a period its source does not divide evenly | yes | yes | no |
| a series' own `authoritative_bars`, at every other period | yes | no | no |
| another instrument's bars: `instrument_feeds` | yes | no | no |

Timeframe literals (spec is the authority; duration is never inferred from
the first two bars):

- seconds `"S"` / `"nS"`
- minutes `"1"`, `"5"`, `"60"`, `"240"` (no `H` suffix; `"1H"` is not a minute)
- days `"D"` / `"nD"`, weeks `"W"` / `"nW"`, months `"M"` / `"nM"`

Count ≥ 1, no leading zeros, no whitespace. `"D"` is not rewritten to `"1D"`;
both name one timeframe. See `native_calendar.hpp` for parse/pairing enumerators.

Supported pairings: passthrough for the same timeframe; same unit with script count a
multiple of input; fixed second/minute durations where script ms is a
multiple of input ms; fixed → D/W/M; D/nD → W/M and W/nW → M. Script finer
than input, or indivisible fixed (`"5"` → `"7"`), is refused at setup.
**Batch** and **Stream** admit monthly input (`M` / `nM`) on those pairings, and
so does the runner, for a `--native-config` program too. Stream D/W/M uses
civil/session next-open stepping.

Each confirmed input is attributed **wholly** to the script period that
contains its input open (OHLC/volume are not split across a calendar
boundary). Script calculation time is not earlier than the latest included
contributor close. A trailing coarser script bucket is calculated at batch
end when its final contributor reaches the calendar's last-traded close, or
when the days that the run lists leave no trading in it behind that input. Both
hold in a selected window too. A bucket of several days, weeks or months shows
the opening of its first day that trades, by the hours and by the days that the
run lists.
Input that stops inside the interval leaves its bucket unfinished, and a program
sees whole periods only. With `calculate_unfinished_period` the batch calculates
that bucket once, at its end, with the inputs there are, as a chart shows its open
bar; the calculation's `completion` is `LazyComplete`. A longer history can give
the same bucket other prices, and so other orders. A stream keeps the bucket open
for its next input either way
(`tests/test_selected_window_native_counts.cpp`).

Session strings: empty or `"24x7"`; comma-separated `HHMM-HHMM` windows;
`2400` as a legal end; overnight wrap; equal start/end as a full day from
that clock; optional `:1234567` mask (`1` = Sunday … `7` = Saturday). A trading
day begins with the first window, and that is the night's, if there is one:
**A part over midnight ends on its trading date, wherever it stands in the text.**
So `0845-1345,1500-0500` and `1500-0500,0845-1345` are the same hours. The night
lies on the evening before the day part, Friday's night opens Monday's day, and
a date in `session_holidays` or `session_corrections` is that of the day part.
TradingView reads the hours in a script's `time()` and `time_close()` so, and
the hours of a chart go by the same words here. Of several parts
over midnight only the first one comes to the front. The order of the
text counts in two cases. One is an `F` that names another day, on the night or
on a part in front of it; a bare `F` on a night says what the night says without
one. The other is a part behind the night that opens earlier than the first one,
as in `2000-2200,2230-0100,0900-1130`: the trading day begins with the evening
there. An evening that ends before midnight is no part over midnight. Behind the
day part, as in `0845-1345,2100-2300`, it is the evening of the same date. To have
it in front of the next one, write it first. That holds for the hours of a chart: you
write them, and their order says where such an evening belongs. In the hours that a
script writes into `time()` and `time_close()` the order says nothing, and each part
belongs to the date on which it ends (@ref mtf). Write a night in one piece: where
`0000-0500,0845-1345,1500-0000` cuts it at midnight, each half counts for the date on
which it trades, and the run warns of it (`session_cut_at_midnight`, @ref report_schema).
`pineforge-live` mostly refuses the history of such a market then, because Monday's first
hours have no bars, and says the warning ahead of that.

Windows joined by a comma lie on one grid: a day's bars count from the start of the
first one, over the break,
and the run's settings show the comma as `U`, which a program may write
itself. A night part, most of it before midnight, with a day part no shorter
than the break between them (`0845-1345,1500-0500`) keeps the comma, and each
counts from its own start. Split by a comma and without named days, each window
opens on its own days, Monday to Friday. An evening in front of a day part opens
on Friday and on Sunday alike, and both belong to Monday. A program's day, week
or month that begins there opens on Friday's evening only if that has a bar,
else on Sunday's; with `series_on_chart_grid` a declared one opens on Friday's
either way. Such hours past midnight show `,U` where bars count over the
break (`1900-0745,U0830-1320`): `U` alone shuts Friday's. To count from another
time, mark the first window: `0930-1200A0900U1300-1600` counts from 09:00.
The last bar of a day ends where trading ends and is calculated with its own
last input, be it a single minute (`0845-1346` in bars of an hour). The hours
also say when a day is over: with `0845-1346` and bars of 15 minutes, a live
run waits for the bar of 13:45 before it hands out the day. If your data never
has that bar, write `0845-1345`: the day then comes with the bar of 13:30.
Timezone names, offsets, and POSIX forms are accepted or refused by
`native_calendar::timezone_accepted`; see that header rather than guessing
IANA aliases. Where a break splits a night part and a day part, both make one trading day. It counts in the week and in the month of the date on which its last part closes, so Friday's night opens Monday's week.

**Batch** may be sparse (missing in-session slots are allowed; no synthetic
prices). **Stream warmup** requires at least one input and every **provided**
input slot to be a complete confirmed interval. Under `Canonical`, missing
in-session bars are refused; under `FeedTolerant`, warmup may omit them,
including an entire trading day. Realtime `stream_push_bar` still refuses an
in-session gap under either policy. Hours that name no days mean Monday to Friday; a stream takes the bars of a weekend beside them, as bars outside the hours. A market that trades at the weekend names its days, for example `1700-1600:1234567`, or uses `24x7`. Where a comma splits a night from a day and no days are named, as in `1900-0745,0830-1320`, a stream takes Friday's evening and Sunday's alike, and the one without a bar is no gap. With named days, as in `1900-0745,0830-1320:23456`, the hours put Monday's night on Friday's evening; a bar that opens it on Sunday's shows that none was due before, and from there on a missing bar is a gap. The dates that a run lists count as well: a day off in `session_holidays`, the hours that a short day in `session_corrections` leaves out, and a whole evening without a bar beside a day off are no gap. The refusal names the first missing bar. With none missing, it names the refused bar if that lies outside the hours.
Hours without named days cannot tell a lost weekend from a rest; a market that trades every day names all seven days, `1700-1600:1234567`. An unfinished coarser **script**
bucket is retained through
Warmup → Realtime. The handoff does not invent a script callback, a future
exclusive close, or a raised floor to a future seal. Empty batch is a valid
completed run with no events.

### The end of a chart's bar in a live run

The close, a break or a listed early end can cut a chart's bar short: the last
`"60"` bar of `0930-1600` holds half an hour, and a `"D"` bar over an intraday
input is complete long before the next day opens. In a live run a chart's bar ends
when the time that the run has been told reaches the end of its trading, by the
hours and by the dates that the run lists. A confirmed bar tells the time of its
own end. So the last bar of a day is calculated behind its own last input and not
with the next day's first one, and a history that ends at the close calculates it,
too. `stream_advance_time(ms)` tells `ms`, on prints as on bars.

The calculation itself is the one of a batch. It stands at the nominal end of the
bar, and on bars its `completion` is `LazyComplete`, for in a batch the next input
completes such a bar. The decision floor lies there as well, so an order that this
calculation sends doesn't trade at an earlier print. Prints and further times go on
from the time that was told.

What still comes for an ended bar is in none of the chart. Behind the usual close a
print reaches `on_native_tick` and the orders that were sent before, and a confirmed
bar is refused, for such a feed doesn't fit the hours. Behind the close of a date with
hours of its own (`session_corrections`) the usual hours still run, and some feeds go
on there. Then a confirmed bar is taken as well, so that no such day ends the run, and
no order trades in either. It is the same with a bar of a Saturday or a Sunday that
trades although the hours name no days: a week and a month have ended with the trading
of their last weekday by then. The print reaches `on_native_tick`, and what a program
trades at once in that hook still trades at it. The bar reaches the declared series
and `on_native_input`, where `completes_script_interval` is false. The run warning
`bars_in_no_chart_bar` names the first of them (@ref report_schema). Whatever comes
before the chart's bar has been calculated belongs to that bar, as in a batch.

A bar of several days, a week or a month can end with days off that the run lists.
Trading on them counts for the next bar (@ref timeframes), so the nominal end of this
one is the opening of the first of them, in a batch as in a live run. With
`AfterCalculation` a trade at the close of a week whose Friday is off has the time of
that Friday's opening, and in an ordinary week that of the next Monday's.

Some feeds send a closing print: one more bar, or trades, stamped at the close
itself, such as a bar of 16:00 behind the one of 15:59. A batch lays it into the
chart's bar that holds this time. On a chart of half hours that is a bar of its own.
With `calc_on_every_history_tick` a script calculates at the prices of that bar, too.
A feed of a live run says with `closing_prints` that it sends one at the last close of
each trading day. The chart's bar then waits there: the print's own bar, a later one, or a
time behind the close ends it. In front of a break inside the day nothing waits. The
chart's bar ends with its last input there, so a print behind it is in none, and the
warning `live_input_at_a_close` names the first one (@ref report_schema). With
`prints_at_breaks` beside it the feed sends one there as well, and the chart's bar waits
at each such break, too. Without the setting a bar stamped at the usual close is refused,
and the refusal names the setting. Only under `FeedTolerant` labels one is still taken
that opens a bar of its own on the chart. A script's run gets both with the facts of its
symbol: `strategy_set_syminfo_metadata(s, "closing_prints", 1)`, or 2 with those in front
of the breaks.

Hours can go on for a while behind a close, as `0845-1345E0845-1346` do. A bar that opens
there belongs to the last one in front of that close. A script's run joins the two
(@ref mtf). A program's joins none, live or over history: join them ahead of the run, or
leave the later one out.

## Higher-timeframe series for native hosts

A bare `NativeStrategyHost` reads a coarser series of its own symbol — Pine's
`request.security(syminfo.tickerid, tf, …)` — by declaring it in the run spec.
The kernel aggregates the accepted input into the declared buckets; there is
no source layer and no Pine expression. On a day on which the clock is set back
or forward, a series within the day has the same bars as a run of its width:
they count the time that has passed since the opening, and every input is in
one of them.

```cpp
NativeTimeframeSubscription hourly;
hourly.tf = "60";                    // e.g. over 15-minute input
hourly.lookahead = false;            // barmerge.lookahead_off (the default)
hourly.gaps = false;                 // barmerge.gaps_off (the default)
// hourly.authoritative_bars = …;    // optional exchange bars, see below
spec.subscriptions.push_back(hourly);

class Host : public NativeStrategyHost {
    void on_native_timeframe_bar(const Bar& bucket,
                                 const NativeTimeframeBarContext& context) override {
        // context.subscription indexes spec.subscriptions
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {
        if (auto hour = native_series_bar(0)) { /* latest delivered bucket */ }
    }
};
```

`subscriptions` is empty by default and every part of this section is inert
for a spec that declares none: no evaluator is registered, no feed is
prepared, `on_native_timeframe_bar` is never called, and the run's
continuation hash is the pre-subscription one.

**A subscription is a series instance, not a period.** Several may declare the
same `tf`; each gets its own evaluator and bucket state, and each is
identified by its own index — in `NativeTimeframeBarContext::subscription` and
in `native_series_bar(index)`. Two `"60"` series over a 15-minute input
deliver the same buckets twice, once per index, in declaration order. The one
thing same-period instances cannot each own is a different
`authoritative_bars` feed. Calendar feeds match by unit and count: `M` and
`1M` share prices, while `3M`, `12M` and `3551W` each have their own. Fixed
feeds match by duration: `60S` and `1` share prices, while `1440` and `D`
are distinct. Two conflicting feeds for the same period are refused
(`DuplicateSubscriptionTimeframe`). Declaring the same bars twice or leaving
one or both feeds empty creates no conflict.

**Validation (at `configure_native`).** Each `tf` must parse. When the kernel
derives a series from the chart feed, `tf` pairs with `input_tf` as `script_tf`
does. For fixed intervals (seconds or minutes), the input interval must divide
the requested interval evenly.

A coarser fixed interval need not be an integer multiple if this subscription
or another for the same period supplies valid, nonempty `authoritative_bars`.
For example, on 60-minute input a 75-minute series is accepted with 75-minute
`authoritative_bars` and refused without them. This exception does not apply
to `script_tf`.

Named refusals:

| `NativeRunSpecError` | Cause |
| --- | --- |
| `InvalidSubscriptionTimeframe` | unparseable literal or a pairing outside the rules above |
| `SubscriptionFinerThanInput` | strictly finer than `input_tf` — a lower-timeframe array is a different contract and is not promoted |
| `DuplicateSubscriptionTimeframe` | two series declaring **different** `authoritative_bars` for the same calendar unit and count, or for fixed periods of equal duration |
| `NotFinitePositive` | a bar in `authoritative_bars` (`SubscriptionBars`) with a non-finite price; at a period the input does not divide evenly also `low`/`high` not bracketing `open`/`close`, or an infinite or negative volume; a zero or negative price and NaN as the volume are admitted, since the kernel trades nothing on these bars |
| `UnorderedSubscriptionBars` | `authoritative_bars` not strictly increasing in time |
| `SubscriptionWithoutTimeframe` | declared together with `timeframe_undetected` |
| `SubscriptionWithoutAuxiliaryFeed` | a series whose `source` is `AuxiliaryFeed` in a spec that declares no feed |
| `SubscriptionFinerThanAuxiliaryFeed` | a series built from the feed and strictly finer than it |
| `UnknownSeriesSource` | a `source` outside its enumeration |

**Delivery.** A bucket is delivered on an accepted input bar, before that
input is aggregated, matched or calculated — so `on_native_input` precedes it
and the input's `on_native_bar` follows it.

- `lookahead = false` (Pine's `barmerge.lookahead_off`): the bucket is
  delivered on the input bar that completes it, never earlier — its **last**
  contributing input bar when that bar closes it (`Confirmed`, a bucket the
  session close or a break in the session clips short of its nominal end
  included: the calendar knows that bar is its window's last), or, for a
  bucket only a later input reveals as complete (a hole over its last slot),
  the next period's **first** input bar (`LazyComplete`), which contributes
  nothing to it. A bucket within the day that is clipped this way holds
  nothing from behind that close, in a batch as in a stream: what prints
  there is a bucket of its own, dated by the close. With the hours
  `0930-1600` and bars of 30 minutes, the `"60"` bucket of 15:30 comes on the
  bar of 15:30 and the bar of 16:00 is the next bucket; with `"240"` the bars
  of 16:00, 16:30 and 17:00 are one bucket. No early end cuts short what lies
  behind the close: where the bars of the date stop at 20:00, the `"240"`
  bucket of 17:30 comes with the next input bar, also on a Friday. With
  `series_on_chart_grid` the hours cut no bucket (*Bars on the grid of a chart*
  below).
- `lookahead = true` (`barmerge.lookahead_on`): the completed bucket's final
  OHLCV is delivered at its **first** contributing input bar, and
  `native_series_bar` answers with it from then on.
- `gaps = false` (Pine's `barmerge.gaps_off`, the default): a delivered bucket
  stands until the next delivery replaces it.
- `gaps = true` (`barmerge.gaps_on`): the series is **cleared** on every
  accepted input bar it delivers no bucket on — `native_series_bar` answers
  `nullopt` there, the empty that stands for `na` — and carries the bucket
  only on the bars it publishes on. Which buckets complete, when they are
  delivered and what they contain are unchanged; `on_native_timeframe_bar` is
  still called exactly once per delivered bucket and never for a cleared bar.
  The push side of a cleared bar is `clear_security(sec_id)`, the counterpart
  of the `evaluate_security` the step dispatches; a bare host leaves both at
  their no-op defaults, a source host's reaches its generated
  `clear_security()`.

**Lookahead warning:** the delivery comes before the input bar is walked, with
`lookahead = false` as well. A bucket that ends with this input is therefore
already complete in `on_native_timeframe_bar`, in `on_native_bar_open` and in
every callback inside the bar: at the opening of a session's last hour,
`native_series_bar` answers with the finished day. The calculation at the bar's
close reads it at its proper time. A host that decides earlier keeps the
bucket's `interval` from `on_native_timeframe_bar` and uses the bucket only when
`interval.last_traded_close_ms` is not later than the bar's own open,
`coordinate.open_ms`.

`NativeTimeframeBarContext::completion` is `Confirmed` when the bucket closed
on its last contributing feed bar and `LazyComplete` when an input revealed
the close without a closing feed bar, such as a primary slice with no auxiliary
bars. `interval` is the bucket's own calendar interval — its
period at the subscription's timeframe, located by its first contributing bar;
`delivered_at_ms` is the input bar the delivery rides on. A bucket still open at the end of the input is never delivered.
A C host, whose `on_timeframe_bar` signature is frozen, reads that interval
with `strategy_native_timeframe_bar_interval_v1` from inside the callback:
`pf_native_timeframe_interval_v1` (`open_ms`, `eligible_open_ms`,
`last_traded_close_ms`, `next_period_open_ms`, `next_input_open_ms`) is a copy
of the kernel's interval, never inferred from the delivered bar or its
delivery time. Anywhere else the call answers `PF_NATIVE_E_STATE`.

**Chronology against the script interval.** The pump is ordered against the
*script* interval, not the raw input. With `script_tf` coarser than
`input_tf`, a script bar can still be open when the first input of a later
interval arrives: a session close clipped it short of its nominal end — the
last `"60"` bar of a 09:30–16:00 session, every `"D"` bar over an intraday
input — or the feed has a hole over its last slot. That input seals it
**lazily** (its calculation's coordinate says `LazyComplete`), and the kernel
runs, in this order and no other:

1. the lazily sealed calculation of script bar *k*. What it calculates sees nothing
   of input *i+1*: the history of the inputs, what the program has collected in
   `on_native_input` and every series are as bar *k*'s own inputs left them;
2. `on_native_input` for input *i+1*. An order sent there trades at that input's
   open or later, never in bar *k*;
3. the deliveries riding on input *i+1*: a bucket it completes, a boundary it
   closes, the clear of a `gaps` series it delivers nothing on, a `lookahead`
   bucket it opens;
4. input *i+1*'s own aggregation, matching and calculation point.

A live run doesn't wait for input *i+1* where the hours or the listed dates end bar
*k*: it calculates the bar behind the bar's own last input, once the deliveries on
that input are done (*The end of a chart's bar in a live run* above). The calls come
in the same order either way.

`seal(k) → deliver(i+1) → calc(i+1)`: a host never calculates a bar against a
bucket that already holds a later input. One consequence: a bucket the kernel
only learns is complete from input *i+1* (`LazyComplete`) reaches the host
after bar *k*'s calculation even when every one of its inputs lies inside
bar *k* — the same input that closes the bucket is the one that seals the bar.

The order is the same with and without `subscriptions`. In a run whose `input_tf`
equals its `script_tf` each input seals its own interval, no script bar is ever
sealed lazily, and the order is the one under **Delivery** above. A
`request.security` site reaches the kernel's pump only at `input_tf ==
script_tf`; on an aggregated chart the Pine adapter keeps its own drive, in this
same order. Pinned by the lazy-seal section of
`tests/test_native_htf_subscriptions.cpp` and by `tests/test_cut_bar_ends_first.cpp`.

**Authoritative bars.** `authoritative_bars` are the exchange's own bars of that timeframe. A completed
bucket takes its OHLCV from the bar keyed to the same period; the aggregator still decides *when* the
bucket completes. Within the day a bar can open inside a bucket and go on behind it. It belongs to the
bucket in which it ends, so that none shows a price from behind its close. Any finite price will do, also
zero or below, and NaN as the volume, because nothing trades on these bars. `native_security_substitutions()`
and `native_security_misses()` report how many completed buckets took one and how many found none.

**Inherited TradingView calibration.** The feed store these bars go into is
TradingView-calibrated, and a host that supplies them inherits its rules:

- A `"W"` / `"M"` series with no feed of its own is built from the installed
  **daily** bars of the same run — first session's daily open, the daily
  extremes, last session's daily close, summed volume — not from a
  re-aggregation of the intraday input. It has the time of the first of them,
  also where the run's own bars begin on a later day of that week or month.
- The bars of an installed feed become that series' periods. Each opens with
  the session that its stamp stands for, also where the file stamps its days
  at midnight or at their own close. A session with no stamp of its own (an
  exchange holiday session that pauses and reopens the same day) therefore
  folds into the **next trade date's** bar, and a data hole inside a stamped
  period is not a close.
- A period the supplied bars only partly cover yields a partial bucket,
  exactly as a partly covered chart would.
- The installed **daily** bars also date where each day opened. A daily
  stamp later than its session-day's day stamp and before its scheduled
  close, with no input bar of that day before it, is a day that traded late,
  and an intraday series lays that day's grid from the stamp: NSE's Muhurat
  session of 2025-10-21 opens 13:45 IST, so its `"60"` bucket is one bar
  stamped 13:45, not 13:15 and 14:15 from the 09:15 day stamp. Every other
  day keeps the symbol's usual intraday grid. A file can also stamp all its days
  behind the opening, as at 18:00 beside `1700-1700`. Where most of them have an
  input bar before such a stamp, a day without one has not opened late either.
- The installed **daily** bars also date the run's own `"D"` script bars when
  an intraday input aggregates into them: each stamp labels the bar holding
  the session instant it covers (the stamp inside a session, else the next
  session's open), unless an input bar the run holds of that bar comes
  before it. With the hours 1800-1700 a daily bar stamped at 17:00 lies in the
  break, so that bar is labelled 17:00 rather than the session's 18:00 open,
  as TradingView dates it on a daily chart backtested
  with the bar magnifier. Only the label moves: the bar's span, closes and
  values stay the calendar's aggregate, a lookup by the label (the bar's
  open, its sub-bars, its session day) is the bar's own, a bar no stamp
  covers keeps the calendar's label, a label never passes an input bar the
  run holds, and a stamp at the calendar's own open changes nothing.
  Pinned by `tests/test_native_day_labels.cpp` and, on TradingView's recordings,
  `tests/test_daily_magnifier_tapes.cpp`.

Declare no `authoritative_bars` and the buckets are a plain aggregation of the
run's own input, with no calibration to inherit. That is the whole choice, and
ADR-0001 records it ("TradingView-calibrated kernel
mechanisms", the authoritative-feed partition row): the rules above follow
from "the supplied
bars are the venue's own bars of that timeframe", so the kernel gates them on
the feed's presence rather than on a separate partition field.

One more rule holds with or without authoritative bars and is keyed by the instrument class in
`spec.type`: an early close (a session-day that ends before its template's end) completes a calendar
period for the exchange classes (`"stock"`, `"futures"`, `"index"`, `"fund"`, `"dr"` and any other word), and does **not** for
`"forex"`, `"cfd"` and `"crypto"`, whose period completes on the next session's first bar instead.
A series within the day goes by the same rule: the bar that a short day leaves open comes with the
day's last input for the exchange classes and for no class at all, and with the next session's first
bar for the others.
With the hours `24x7` the class decides only for a day, a week or a month with bars of its own or of its days:
every other bar that the inputs leave open comes with the first input behind its end, for every class.
On hours that begin a day at night the last whole bar before the close ends the day for every class, if no
bar comes in the rest behind it: with `1500-0500,0845-1346` and bars of 15 minutes all that ends with the
day comes with the bar of 13:30. A stream does not know that none comes, and waits for the next bar.
Where that last whole bar is missing, the day, and a week or a month that ends with it, comes with the next
session's first bar for every class. A series within the day goes by the class there, too.
The C ABI's `strategy_set_syminfo_type` fixes these words. A compiled strategy goes by them only without a
list of trading days (`session_holidays`, `session_corrections`). With one the list says when a day ends,
for every class: the days that it names at their listed close, all others at the usual one. Where the
chart's bars stop earlier, the value comes with the next session's first bar. Without a list it does so for
every class, too, where the hours leave no close between two days, as `1700-1700` does.
A program's series do so for every class with `series_wait_for_close`, and then a backtest and a live run
agree on such a day (on the grid of a chart with one exception, see *Bars on the grid of a chart* below). A
day on the run's list ends at its listed close with that word as without it.
Inputs can come behind an early close while the usual hours still run: over history a program's own series
takes the chart's bar that reaches the close with all of its inputs, while the length of the bar that a
compiled strategy requests says which of them it has (*Holidays and dates with hours of their own* in
@ref timeframes).

Every calendar series also closes each bucket **once**, and not while the next
input bar the run holds still belongs to its period. A session template that
knows Monday to Friday ends a week at Friday's close; an exchange that trades a
weekend session inside that week (NSE's Budget-day Sunday of 2026-02-01) keeps
the week open until that session's last bar, where the series advances one
bucket. A bar with no known successor -- a stream, the feed's last bar --
keeps the template's rule, and a later bar of an already closed period merges
into it without completing it again. A week or a month ends with the last day
that the hours name, also one of the weekend, in a batch as in a stream. Pinned by
`tests/test_calendar_bucket_closes_once.cpp` and `tests/test_native_htf_subscriptions.cpp`.

**Bars outside the hours.** Every bar that the program hands over counts in its
own series, also one that opens outside `session`. A day begins with the
opening of the hours, so the bars ahead of an opening end the day before. Take
half hours from 04:00 to 20:00 and the hours `0930-1600`. In a batch, Thursday's
day runs to Friday 09:00 and is delivered on that bar (32 bars). In a stream a
day ends at its close: it is delivered on the bar of 15:30 (13 bars), and the
bars behind it, up to the next opening, are in no day. On a Monday the bars from
04:00 to 09:00 belong to the Sunday; they are a day of their own (11 bars).
`spec.session_kind = "regular"` leaves a bar that opens outside the hours out of
every series of days, weeks and months; `"extended"` and the empty word, the
default, keep it. A series within the day holds every bar under each word. A bar
inside the hours counts on every date, also on a Saturday beside `0930-1600:23456` or
`1700-1600:23456`. Under `"regular"` only hours that name their days and have a night apart from the day,
such as `1500-0500,0845-1345:23456`, leave such a date out, and even then a week or a month
with `authoritative_bars` holds it: it isn't over before the last bar that these cover. A bar
that opens in a break of the hours and trades behind it counts as one inside them.
So does the closing print: a bar that opens exactly at the close of its date, the usual
one or an early one, or in front of a break, with no other behind it before the hours open
again. One that stands alone a good while later, such as at 14:30 behind the auction of
13:30, changes nothing there, but it does behind an early close. Round the clock, as on
`1700-1700`, only the bar in front of a date without trading is one, such as that of Friday's
close. Once a batch has had an early bar, or two in a row behind a close (the first of them
at it or later, the next one no more than an input bar behind), a bar at a close is late
trading, and at an early close it is a print only behind a day that
ended with one. With `closing_prints` neither matters. In a stream nobody knows yet what
follows. There such a bar counts if `closing_prints` is set, and the day waits for the one
at its close.

**Bars on the grid of a chart.** With `series_on_chart_grid` the bars of the
declared series lie on the grid of a chart, as those that a compiled strategy
requests do. Six things change:

- The trading hours do not cut a bar within the day: it holds every input of its
  cell, also from behind the close. With the hours `0930-1600` and bars of 30
  minutes, the `"60"` bucket of 15:30 holds the bars of 15:30 and 16:00 and comes
  on the bar of 16:00. A stream does not know the next input: there it comes on
  the bar of 15:30, and what prints behind the close in the same cell is in no
  bucket.
- A bar that a break cuts comes with the first input behind the break
  (`LazyComplete`): with `0900-1130U1230-1500` the `"60"` bucket of 11:00 comes on
  the bar of 12:30, not on its own. Where each part of the day counts from its own
  start, as in `0845-1345,1500-0500`, the grid itself ends at the break, and the
  bucket comes with its last input all the same.
- Under the word `"regular"` a night apart from the day counts on every date, also where
  the hours name their days: with `1500-0500,0845-1345:23456` the bars of a Saturday that
  trades are in a day, a week and a month, with those of Friday's evening. Without the
  grid these leave out the Saturday's own (*Bars outside the hours*).
- The first week or month of a run has the time at which it opens itself, though the
  data begin later: round the clock, and in hours with a break that name some days but
  not all seven, or name none and have a comma at the break, if a part of them runs past
  midnight or opens on the
  evening before. With `1500-0500,0845-1345:23456` and data from a Wednesday on, that
  week opens on the Friday before, at 15:00. There every one with bars of its own does
  so, too; made of bars of a day or longer it opens with its own bar, if that is later.
  Without such bars, one made of bars longer than a day opens with its first day that
  trades by the hours, whatever these are: on a chart of weeks October 2024 opens on
  Tuesday the 1st. If the week that begins it opens later, the days before were off, and
  it opens with that week. All the others are dated by their first day with a bar either
  way, and a list of trading dates names the first day either way.
  Where an evening in front of a day part opens on Friday and on Sunday alike, a day,
  week or month that begins there opens on Friday's. A bar of the chart itself, made
  from inputs shorter than a day, opens on Sunday's if its first input lies there, also
  where named days put the night of a Monday on Friday's evening. Without an input at
  night it goes by the other weekends of the run, if the hours name no days.
- Round the clock, a day, a week or a month that has bars of its own waits for its
  close, whatever `type` says. These are its `authoritative_bars`, or for a week or a
  month those of the days. With `24x7`, the type `stock` and no input on a Tuesday
  after 06:00, Tuesday's bar comes with Wednesday's first input (`LazyComplete`), not
  with its own last one. Hours such as `1700-1700` have no close between two days
  either: there every bar does so, one within the day too, with bars of its own or
  without.
- A bar that waits for its close (with `series_wait_for_close`, by the types
  `forex`, `cfd` and `crypto`, or in such hours) ends with the chart's bar that
  reaches the close, also when the last inputs of that chart bar are missing. With
  the hours `0900-1600` and a chart of 60 minutes made from inputs of 15, a day whose
  last input is the one of 15:15 ends its `"240"` and `"D"` buckets on that input. A
  stream does not know that none follows: there they come with the first input of the
  next session. In hours
  whose night stands apart from the day, as in `1500-0500,0845-1350:23456`, the last
  whole bar before the close is enough: on a chart of 15 minutes Friday's bar of 13:30
  ends the week. The run warning `request_ended_next_day` counts the days on which a
  bucket had to wait.

Pinned by `tests/test_htf_session_close_completion.cpp`,
`tests/test_native_htf_subscriptions.cpp` and
`tests/test_waiting_series_script_and_program.cpp`.

**Declaring at begin.** A host whose series are known only to its own
begin-time registration calls
`declare_timeframe_subscriptions(std::vector<NativeTimeframeSubscription>)`
from inside `on_native_run_begin`. The list replaces the staged spec's
`subscriptions`, so the staged spec keeps naming exactly what ran and the run's
continuation identity folds the declared series. The call is legal only there:
anywhere else, and for a list this run's `input_tf` would refuse (the same
validation `configure_native` applies), it stages nothing, changes nothing and
answers `false`. It is not virtual — the host calls the kernel here.

Those are two refusals and one bit, so the call has a second spelling that
names them: `declare_timeframe_subscriptions_result(...)` answers a
`NativeSetupResult`, exactly as `configure_native` answers the identical
validation. A judged list carries that validation's own first error and field
(`SubscriptionFinerThanInput` at `SubscriptionTimeframe`, and the rest of the
table under *Validation (at `configure_native`)* above); a call made anywhere
but inside
`on_native_run_begin` — or on a host that has already failed — judged no list
at all and is `NativeRunSpecError::WrongPhase` at `NativeRunSpecField::None`.
The bool spelling is `...status == NativeSetupStatus::Applied` and nothing
else: same staging, same commands, same answer.

The kernel registers the declared series **after** `on_native_run_begin`
returns, which is what makes that hook usable: a host that registers its own
`request.security` evaluators there (clearing
`BacktestEngine::security_eval_states_` first, as generated code does) can no
longer erase the kernel's registration, and the kernel appends its own states
after the host's rather than in place of them. The previous run's declared
series are torn down **before** that callback, so an evaluator state the
callback registers itself — even one identical to what the kernel registered
last run, as a host moving a series from the kernel's drive to its own does —
is the host's and stays. Two consequences worth stating: `native_series_bar`
answers `nullopt` for every index *inside* `on_native_run_begin` (nothing is
registered yet), and the kernel feeds only the evaluator states it registered
itself.

**Feeds the host installed itself survive.** `set_native_security_feed` — the
store the C ABI's `strategy_set_native_security_feed` writes — is host ingress
installed before a run. A later begin re-registers the kernel's own series and
removes only the feeds that registration installed; a feed the host put there
stays, and is simply replaced if a later begin declares `authoritative_bars`
of its own for the same period.

**The Pine adapter on subscriptions.** The source host runs its own
plain `request.security` sites through exactly this path. After generated
`configure_security_evaluators()` has registered them inside
`on_native_run_begin`, the adapter declares one series instance per site —
`tf` from the site, `gaps` from `barmerge.gaps_on`, `lookahead` off, no
`authoritative_bars` (a feed installed through `set_native_security_feed`
stays the store's) — through `declare_timeframe_subscriptions`, drops its own
registration, and the kernel registers the same sites `sec_id` by index and
steps them with its pump; the adapter's own pump feeds nothing for that run
(`PineStrategyHost::declare_security_sites_to_kernel`). The route is taken only
where the kernel step *is* the Pine step: a batch run with `input_tf ==
script_tf`, no auxiliary feed, no requested openings to filter and no historical
lookahead projection. Each site uses `lookahead_off` and needs neither Heikin-Ashi
nor lower-timeframe processing. Every
other shape — streams (the kernel takes confirmed bars only), the bar
magnifier and aggregated charts (the calling-bar deferrals), `lookahead_on`
(per-input peeks and the merge latch), `ticker.heikinashi`, both
`request.security_lower_tf` paths, the auxiliary slice, a longer request that
can have a bar which opens in a break, and so needs the rows behind the
break — keeps the adapter's
own drive, unchanged. The corpus' 23 `request.security` probes are all of the
first kind but the two lower-timeframe ones; their trades are byte-identical
on either drive, which is the parity evidence for the kernel pump. Every
condition of the predicate is pinned, with what it changes where it can be
tripped alone, by `tests/test_adapter_security_route_conditions.cpp`: on the
feeds measured the magnifier and an aggregated chart change no delivered
value (conservative exclusions, not calling-bar deferrals the kernel lacks),
while the data window, the projection's incomplete tail, `lookahead_on` and a
request longer than one chart bar and shorter than two can change the result. A
registry whose `sec_id`s are not dense from 0 and a pairing the kernel refuses at
`declare_timeframe_subscriptions` keep the evaluator too.

**Streams.** `stream_begin` accepts a non-empty `subscriptions`, so a
forward-execution host reads the same series a backtest of the same bars
reads. The warmup resolves the series exactly as a `run()` over those same
warmup bars does — the same buckets, at the same delivery points, in the same
callback order — and each pushed live bar then extends the bucket the warmup
left open, delivering it before the calculation of the bar that completed it.
Live specifics:

- `lookahead = true` changes the **warmup** only. Pine's lookahead is a
  historical-resolution mode, and a realtime bar has no future to resolve
  over, so a live bucket is delivered when it completes under both modes.
- A calendar (`D` / `W` / `M`) bucket closes on its period end or its session
  close, and a stream reaches both on its own: a session-clipped daily series
  over a warmup that stops mid-session is the batch's series bucket for
  bucket. The one completion rule a stream cannot use is the fallback that
  closes a period on its last input because the *next* input's stamp is
  already known — a batch has that stamp for every bar but its last, and a
  stream never has it for the bar it has just received. A period whose input simply stops early therefore waits for the next period's first
  pushed bar and arrives as `LazyComplete`. A session-clipped bucket is different: the
  calendar closes it on its own last contributing bar and delivers it `Confirmed`.
- `authoritative_bars` are installed once, at begin, and therefore cover the
  buckets the warmup completes. A live bucket with no authoritative bar of its
  own aggregates the pushed input and is counted by
  `native_security_misses()`.
- A bucket still open when the stream ends is not delivered by `stream_end`,
  exactly as a batch never delivers the input's trailing partial bucket.
- A stream that declares a series takes **confirmed bars only**: tick input
  is refused by name. An observed-tick slot is finalized after its own
  matching pass, so it has no batch counterpart a bucket could be built from.
  `stream_advance_time` is taken: it says that nothing traded up to its time
  and makes no bar.

A spec that declares no series is untouched by all of this: its stream event
sequence, continuation hash and `stream_state_hash()` are the pre-subscription
ones.

**Limits.** A series finer than the input is refused at configure, not
emulated, unless it is built from an auxiliary finer feed the host declares
("The auxiliary finer feed" below). Another symbol is addressable as data: a
series reads another instrument's own bars from a feed the host installs
("Instrument feeds: another symbol's bars" below), merged by interval and
aggregated by nothing. There is no chart-slice mapping.

### The auxiliary finer feed

A host whose input is 15-minute bars may also hold the 1-minute bars of the
same symbol. It hands them to the kernel as the run's **auxiliary feed** and
names, per series, which bars the series is built from:

```cpp
NativeAuxiliaryFeed feed;
feed.tf = "1";                       // strictly finer than input_tf
feed.bars = one_minute_bars;         // strictly increasing; may be empty
spec.auxiliary_feed = feed;

NativeTimeframeSubscription five;
five.tf = "5";                       // finer than the 15-minute input
five.source = NativeSeriesSource::AuxiliaryFeed;
spec.subscriptions.push_back(five);
```

`auxiliary_feed` is absent by default and `source` defaults to
`NativeSeriesSource::Input`, so every part of this section is inert for a spec
that uses neither: nothing is stored, nothing is routed, and both the series
digest and the run-spec digest are the ones they were before the fields
existed (each folds only where a host opted in). The feed drives nothing by
itself — no matching point, no calculation, no script bar; it is read only by
the series that name it.

For a series built from the auxiliary feed, the subscription rules above use
the **feed's** timeframe in place of `input_tf`. The series may be finer than
the input (`"5"` over a `"15"` input and a `"1"` feed), equal to it, or coarser
(`"60"`, `"D"`). A series of the feed's own timeframe passes every feed bar through.
`lookahead`, `gaps`, `authoritative_bars`, the series-instance rule, the
callback, the pull accessor and the chronology against the script interval
are all as above; a series still built from the input is unchanged by the
feed's presence, `SubscriptionFinerThanInput` included.

**Routing is by time, and by nothing else.** When an input bar is accepted,
every feed bar not yet consumed that opened **before that input's period
ended** (`NativeInterval::next_period_open_ms` of the input's own interval) is
folded, in feed order, into each `AuxiliaryFeed` series, at the delivery point
every series has: after `on_native_input`, before that input is aggregated,
matched or calculated. So:

- bars inside an input ride on it, and a series finer than the input delivers
  several buckets on one input, oldest first (`NativeTimeframeBarContext::
  interval` is then the bucket's own span, read over the feed's timeframe,
  and `delivered_at_ms` stays the input bar);
- bars in a hole of the input ride on the next accepted input;
- bars **earlier than the first input** are folded on that first input — this
  is how a host supplies history the input does not reach, and a bucket that
  history completes is delivered there, ahead of the input's own;
- bars later than the last input's period are never folded;
- a bucket the *feed* leaves short is learned complete only from the next feed
  bar (`LazyComplete`), which rides on a later input.

Under `lookahead = true` a bucket's final values are delivered on the input
whose slice held its **first** feed bar. Deliveries riding on one input arrive
series by series in declaration order, each series' buckets oldest first.

**Validation.** At `configure_native`, and by the same rules at begin.
`validate_native_auxiliary_feed`, and `validate_native_timeframe_subscriptions`
with the feed as its fourth argument, know no run and judge as for one without
`BatchStructuralBars`:

| `NativeRunSpecError` | Cause |
| --- | --- |
| `InvalidAuxiliaryFeedTimeframe` | unparseable literal, or a pairing under `input_tf` an input would not accept under a `script_tf` (`"10"` under `"15"`) |
| `AuxiliaryFeedNotFinerThanInput` | the input's own period, or coarser |
| `UnorderedAuxiliaryFeedBars` | bars not strictly increasing in time |
| `InvalidAuxiliaryFeedBar` | a bar `native_live_bar_structurally_valid` refuses (non-finite price, `low`/`high` not bracketing `open`/`close`, infinite or negative volume; unless the run sets `BatchStructuralBars`, also a price of zero or below and NaN as the volume) |
| `AuxiliaryFeedWithoutTimeframe` | declared together with `timeframe_undetected` |

**Declaring at begin.** `declare_auxiliary_feed(std::optional<
NativeAuxiliaryFeed>)` is the feed's counterpart of
`declare_timeframe_subscriptions`: legal only inside `on_native_run_begin`,
replacing the staged spec's feed (`nullopt` withdraws it) before the kernel
registers, so the staged spec names what ran and the continuation identity
folds it. The feed is judged together with the series staged at that moment —
a host that names both at begin declares the **feed first and its series
second** — and a declaration that would leave a staged `AuxiliaryFeed` series
without its bars, or finer than them, changes nothing and answers `false`.
`declare_auxiliary_feed_result(...)` is the same call answering a
`NativeSetupResult`: `AuxiliaryFeedNotFinerThanInput` at
`AuxiliaryFeedTimeframe` for a feed the input refuses,
`SubscriptionWithoutAuxiliaryFeed` at `SubscriptionSource` for a withdrawal
that would strand a staged series, and `WrongPhase` at `None` for a call made
outside `on_native_run_begin`. The bool is that result's `status`.

**Streams.** The begin-time feed covers what the host knows then; the warmup
resolves its series exactly as a `run()` over the same inputs and the same
feed does. Live, the host appends each input's finer bars and then pushes the
input:

```cpp
host.append_auxiliary_bars(finer.data(), finer.size());  // the 15 one-minute bars
host.stream_push_bar(quarter_hour_bar);                   // the input they belong to
```

Appended bars join the feed behind every bar it holds and are routed by the
very rule above, so a stream fed this way reads the batch's series, bucket for
bucket and delivery point for delivery point
(`tests/test_native_auxiliary_feed_stream.cpp`). Bars the begin-time feed
already holds beyond the warmup are consumed by the live inputs the same way.
`append_auxiliary_bars` refuses **by name, changing nothing and without
failing the host**: a run that is not realtime, a run that declared no feed,
bars out of order or not after the feed's last bar, a bar with invalid OHLCV,
and a bar that opened inside an input period already accepted — its slice is
closed, and folding it late would build a series no batch of the same bars
could. Called from inside a callback it is the contract failure every
reentrant stream input is.

Those names are values, not just text: `append_auxiliary_bars_result(...)`
answers a `NativeAuxiliaryAppendResult` — a `NativeSetupStatus`, a
`NativeAuxiliaryAppendError` (`NotRealtime`, `NoAuxiliaryFeed`,
`InvalidBarArray`, `InvalidBar`, `UnorderedBars`,
`InputPeriodAlreadyAccepted`, plus `HostFailed` and `Reentrant` for the two
legality refusals every public stream input shares, and `AllocationFailure`)
and the `index` of the bar **of that call** it stopped on. `last_error()` is
the presentation text beside it, unchanged, and the bool spelling is that
result's `status`. Appended bars are durable input and are folded
into the continuation hash (count and running content digest), as is each
feed-built series' cursor; the one completion rule a stream cannot use —
closing a period on its last bar because the *next* bar's stamp is already
known — applies to the feed's own successor exactly as it does to the input's.

**What this is not.** It is not the Pine source host's split-feed path.
`BacktestEngine::set_aux_security_feed` — the C ABI's
`strategy_set_aux_security_feed` — stays that host's door: on a bare host it
answers `false`, exactly as before, and the generic door is
`NativeRunSpec::auxiliary_feed`. TradingView's
chart-slice mapping (chart bars re-keyed by the session they cover, calendar
charts routed by their actual stamps, history from the data start), the
calling-bar completions and the deferred first-bucket
publication are state and code of `source::PineStrategyHost`
(`src/source/pine_aux_security.cpp`) and are not reachable from a native host.

**Limit.** A native run takes one auxiliary feed. A compiled strategy can take two:
the one set through `BacktestEngine::set_aux_security_feed` (C export
`strategy_set_aux_security_feed`) and beside it one strictly finer feed that divides it
(C export `strategy_set_aux_security_finer_feed`). The second serves the requests finer
than the first feed and a whole multiple of its own timeframe. A request finer than
every attached feed has no loaded bars
([#1111](https://github.com/pineforge-4pass/pineforge-engine/issues/1111), [#1108](https://github.com/pineforge-4pass/pineforge-engine/issues/1108)).

**The Pine adapter keeps its own auxiliary drive — retained, measured.** The
adapter's plain sites already run on kernel subscriptions
where the kernel step *is* the Pine step ("The Pine adapter on subscriptions"
above), and an auxiliary feed is one of the shapes that route excludes. It
stays excluded, on three measurements:

1. **No population can witness the move.** 0 of the corpus' 312 probes install
   an auxiliary feed (`git -C corpus grep -l aux_security` is empty at the
   pinned corpus), so whole-corpus byte-identity says
   nothing about a re-lowered auxiliary path either way.
2. **The slice is not the generic one.** An opening before the UTC data
   date contributes nothing to a request. Eligible auxiliary bars before the
   first chart open advance history without entering the first chart array.
   The kernel instead folds available history on the first input
   (`tests/test_native_auxiliary_feed_twin.cpp`, row B). Finer requests also
   use the adapter's close or first-bucket merge rules
   (`calling_close_completes_partial` / `calling_open_latches_first`).
3. **The evaluation point differs on every shape**, the congruent one
   included. The adapter publishes a chart bar's slice at that bar's
   *calculation*, after the bar's own matching pass; the kernel delivers a
   series on the accepted input, *before* it is matched. With a position
   opened at bar 1's open, the adapter evaluates bar 1's bucket against a
   position of 1 and the kernel delivers it against 0 (same twin, row C). A
   generated `evaluate_security` body is opaque to any routing predicate, so
   no predicate can prove that move neutral.

On the congruent shape — a feed that begins at the first chart bar, a plain
`lookahead_off` site no finer than the chart — the two series *are* the same
buckets read at the same calculations (row A): the generic feed can express
it. Re-lowering it waits on a population that exercises it.

**What the kernel keeps, and what it does not.** The machinery a subscription
runs on is the kernel's and is generic: the evaluator registry
(`BacktestEngine::SecurityEvalState` — series id, timeframe, its
`TimeframeAggregator`, the current bucket, the feed / evaluation counters and
the native-feed routing), `register_security_eval(sec_id, tf, input_tf)`, the
feed store (`set_native_security_feed`, `prepare_native_security_feeds`) and
one evaluator step, `feed_security_eval_state(state, bar)`: aggregate the
input, give a completed bucket the authoritative bar keyed to its period, and
publish it. That step has no publication modes — `lookahead` and `gaps` above
are the consumer's delivery rules, applied around it.

TradingView's `request.security` semantics are **not** in the kernel. The
`barmerge.lookahead_on` merge latch and the finer bars it holds back until the
chart body has run, `barmerge.gaps_on`, `ticker.heikinashi` substitution, the
requested data window, the historical lookahead projection,
`request.security_lower_tf` arrays and
the `validate_security_timeframes` diagnostics are state and code of the Pine
source host (`source::PineStrategyHost`, `src/source/pine_security_eval.cpp`):
a per-`sec_id` table, `source::PineSecurityEvalState`, kept beside the generic
state of the same id and folded into the source hash extension under its own
domain (`pineforge-source-security/vN`, only when a site is registered). For
the sites that need those rules the source host composes its own evaluator
step from the same kernel primitives and the kernel never calls into it; its
plain sites it declares as subscriptions ("The Pine adapter on subscriptions"
above), and the kernel's step is then the only step. A native host therefore
cannot reach any of those rules, and none of them can change a subscription's
buckets.

### Instrument feeds: another symbol's bars

A host whose chart is one instrument may read another's bars: a dollar index
beside a stock, a yield beside a future. It installs the other instrument's own
bars as data and names, per series, which instrument the series reads:

```cpp
NativeInstrumentFeed dxy;
dxy.instrument = "TVC:DXY";   // an opaque key, compared byte for byte
dxy.tf = "15";                // part of the key; it pairs with nothing
dxy.bars = dxy_bars;          // strictly increasing opens
dxy.close_ms = dxy_closes;    // each bar's own close
spec.instrument_feeds.push_back(dxy);

NativeTimeframeSubscription series;
series.tf = "15";
series.source = NativeSeriesSource::InstrumentFeed;
series.instrument = "TVC:DXY";
spec.subscriptions.push_back(series);
```

`instrument_feeds` is empty by default and `instrument` is empty on every other
series; the run-spec digest folds the feeds only when a host installed one, so
every spec that uses neither keeps the digest it had. A feed drives nothing by
itself -- no matching point, no calculation, no script bar -- and **the kernel
guesses no calendar for the other instrument**: a bar opens at its timestamp and
closes at `close_ms[i]`, as the feed says (a 240-minute bar its session clips at
13:26Z closes at 13:26Z). A feed may carry named `columns`, one value per bar (a
footprint delta); the kernel validates and digests them and reads nothing in
them.

**Delivery is by interval, and by nothing else.** On each accepted input, every
bar of the feed not yet handed to the series that is visible at that input is
handed over, in feed order, at the delivery point every series has (after
`on_native_input`, before the input is aggregated, matched or calculated):

- `lookahead = false`: bars whose `close_ms` is at or before the input's
  `NativeInterval::last_traded_close_ms` -- the bars that have closed by the
  time the input has; the lookahead warning under **Delivery** above holds here
  too;
- `lookahead = true`: bars whose open is at or before the input's
  `NativeInterval::open_ms` -- the bar in progress at the input's open
  included, with the final values the feed gives it.

The last bar handed over is the series' value (`native_series_bar()`), each
delivery reaches `on_native_timeframe_bar`, and every bar is handed over exactly
once, in order, so a host that counts deliveries knows each bar's feed index,
and so its column values. Bars earlier than the first input ride on that first
input (history); bars the feed carries past the last input's horizon are never
handed over. `gaps` is the subscription contract's: `true` clears the series on
every accepted input that hands it nothing. The callback's `interval` is the
bar's own -- open and eligible open its timestamp, last traded close and next
period open its `close_ms`, next input open the next feed bar's open -- and its
completion is `Confirmed`. The input's interval is its calendar interval: on the
tolerant raw-label ingress, whose inputs carry no duration, it is the interval
the run's session, zone and input timeframe give the input's label.

Two consequences, both pinned on synthetic bars by
`tests/test_native_instrument_feed.cpp` in the shapes measured
against TradingView: a daily bar of another instrument that closes after the
chart's session close is seen one chart day late, and a weekday-only feed is
carried over a 24x7 chart's weekend under `gaps = false` and reads empty there
under `gaps = true`.

**Validation.** At `configure_native`, and by the same functions at begin
(`validate_native_instrument_feeds`, and `validate_native_timeframe_subscriptions`
with the feeds as its fifth argument):

| `NativeRunSpecError` | Cause |
| --- | --- |
| `EmptyRequiredString` | an empty instrument key, on a feed (`InstrumentFeedInstrument`) or on an InstrumentFeed series (`SubscriptionInstrument`) |
| `InvalidInstrumentFeedTimeframe` | the feed's literal does not parse |
| `DuplicateInstrumentFeed` | two feeds with one (instrument, timeframe) key; `"D"` and `"1D"` are one key |
| `UnorderedInstrumentFeedBars` | opens that are not strictly increasing |
| `InvalidInstrumentFeedBar` | a non-finite price, or a volume that is neither NaN nor finite and nonnegative; a zero or negative price is admitted, since the kernel trades nothing on the feed |
| `InvalidInstrumentFeedClose` | `close_ms` of another length than the bars, a close at or before its bar's open, or one after the next bar's open |
| `InvalidInstrumentFeedColumn` | an empty or repeated column name, or a column of another length than the bars |
| `SubscriptionWithoutInstrumentFeed` | an InstrumentFeed series naming an (instrument, `tf`) no feed installs |
| `InstrumentSubscriptionBars` | an InstrumentFeed series that declares `authoritative_bars` |
| `InstrumentOnNonInstrumentSeries` | an instrument key on an Input or AuxiliaryFeed series |

**Streams refuse them.** A feed is installed whole at begin and has no realtime
ingress, so `stream_begin` refuses a spec that installs one ("native instrument
feeds are not supported by streaming") and leaves the host Ready. C has no
spelling for either field (the 1.0 C boundary table's "instrument feeds" row).

**The Pine adapter on instrument feeds.** A generated `request.security` of
another symbol registers its site with the symbol-key overload
`register_security_eval(sec_id, symbol, tf, input_tf, lookahead_on, gaps_on,
ignore_invalid_symbol)` (`PINEFORGE_HAS_SYMBOL_SECURITY_EVAL_V1`), and reads
the bars its host was handed through `strategy_set_symbol_feed`,
`strategy_set_symbol_feed_column` and `strategy_set_symbol_facts`
(`pineforge.h`). The source host projects those feeds as the run's
`instrument_feeds` and declares no series for them: it merges their bars itself,
per chart bar, since a chart can be cut from finer input. When a chart bar opens it
runs the site's payload on every bar that this chart bar is the first to show, in
the requested context: history offsets and TA state over the context's own
bars, `bar_index` the context's, `time_close` the bar's own close, `syminfo.*`
the symbol's facts (`syminfo.tickerid` is the string the script passed).
The `session` fact gives the clock its local hours, for example `1700-1600` or
`24x7`, and `session_kind` gives `syminfo.session` its kind. Without hours the
day starts at local midnight, and a request of minutes or hours that reads
`session.ismarket` or another `session` flag fails the run closed.

TradingView's merge goes by the chart bar's own period: it shows the bars closed
by the end of the chart bar's calendar interval (lookahead off) or opened by its
start (lookahead on). On a D, W or M chart it also shows those closed by the chart
bar's `time_close` (lookahead off), or opened by its `time` (lookahead on, an
intraday requested timeframe). The two agree wherever the
chart bar's stamp opens its own session; where a feed stamps its daily bars
inside its session's break, the calendar reads such a
label as the session that closes at it (`tests/test_foreign_break_stamp_tapes.cpp`).
`barmerge.gaps_on` reads na on a chart bar that received no new bar (through
the generated `clear_security()`, which also clears the payload's own history
series, as for a same-symbol site). A symbol whose facts say it is invalid
reads na under `ignore_invalid_symbol` and fails the run closed without it; a
registered symbol with no installed feed fails the run closed, naming the
symbol and the timeframe, while a feed installed with no bars reads na.

Recorded request series -- TradingView's own per-chart-bar values of
`request.earnings`, `dividends`, `splits` and `financial`, installed by
`strategy_set_recorded_series` -- are the adapter's alone:
`recorded_series_value(key)` reads the value recorded for the chart bar's open
time, na where the series has no row (on every bar for a series installed without
rows), and a key nobody installed fails the read closed. `stream_begin` refuses
a source host holding a symbol feed or a recorded series ("request.security
symbol feeds and recorded request series support historical runs only"), and
each of the four setters answers -1 while a run is in progress. `scripts/run_strategy.py` installs all of it
from the probe's pinned requests manifest when `PINEFORGE_REQUESTS_ROOT` is set
(`<root>/<probe>/requests.json`, schema `pineforge-probe-requests/v1`, each
file it names under `<root>/<probe>/files/<sha256>`), and records
each feed's key, sha256 and bar count in the run provenance. The chart's own
bars, which `strategy_set_chart_bars` installs for a run on finer input, meet
the same two refusals; a stream's reads "the chart's own bars support historical
runs only". A stream refuses the feed beside them (`strategy_set_aux_security_feed`) as well.

### Aggregating a coarser bar without declaring a series

A host that wants only the running aggregate — no series instance, no
`gaps`/`lookahead` rule, nothing folded into the continuation identity —
aggregates the input itself. `TimeframeAggregator` (`timeframe.hpp:746`) is
public and engine-free; feed it from `on_native_input`, which runs once per
accepted confirmed input bar before that bar is aggregated or matched
(`on_native_input` `native_host.hpp:818`). Include
`<pineforge/timeframe.hpp>`:

```cpp
class Htf final : public pineforge::NativeStrategyHost {
    pineforge::TimeframeAggregator daily_{"D", "15"};   // script_tf, input_tf
    std::optional<pineforge::Bar> last_daily_;

    void on_native_input(const pineforge::Bar& bar,
                         const pineforge::NativeInputContext&) override {
        const pineforge::AggregatedBar aggregate = daily_.feed(bar);
        if (aggregate.is_complete) last_daily_ = aggregate.bar;
    }

    void on_native_bar(const pineforge::Bar&,
                       const pineforge::NativeDecisionContext&) override {
        if (!last_daily_) return;   // confirmed-only HTF value
        // ... submit against last_daily_->close ...
    }
};
```

Only completed buckets are published, and `on_native_bar` runs when the bar is
over, so this recipe has no lookahead. In `on_native_bar_open` or in
`on_native_applied`, `last_daily_` can already hold the close of the bar that is
being walked. It is the same class the kernel's own subscription evaluator
aggregates with, and the one that the Pine scheduler walks its input span with
(`ScriptBucketCursor::next` `native_execution_consumer.cpp:21005-21050`). What it does
**not** give you is what a
declared subscription does: an `authoritative_bars` feed, the `gaps` and
`lookahead` delivery rules, the lazy-seal chronology, a C spelling, and the
series' place in the run's continuous identity. Prefer `subscriptions` unless
you want none of those.

With a zone and hours as its third and fourth argument the class counts as a run
does: windows joined by a comma lie on one grid. With hours of several windows
the hours also end a bar that they cut; with one window, call
`set_hours_end_bars(true)` for a run's bars. `native_calendar::parse_session` and
`preflight_native_inputs` read the same hours, and a parsed calendar's own text
shows a comma that joins as `U`. For hours in which every comma starts a new
grid, as in a script, give `native_calendar::as_written` as the last argument to
any of the three.

`set_native_security_feed` (`native_host.hpp:2205`) is the host ingress for
`authoritative_bars` installed before a run — see *Authoritative bars* above —
and not a way to register a series: registration is
`NativeRunSpec::subscriptions` or `declare_timeframe_subscriptions`. In-run the
setter is a source mutation and **throws**, latching `Failed`
(`UnsupportedSource`) through `guard_native_mutation`
(`engine_aux_security.cpp:103`, `guard_native_mutation` `engine_consumer.cpp:197`).

## Batch OHLCV vs ticks vs quiet

Two driver models only: confirmed OHLCV and observed ticks. Mixing them on
one stream is refused. The script-bar **calculation** callback is
`on_native_bar`, one per completed script bucket; the opening, tick and
post-fill hooks fire in addition to it, not instead of it. Calculation is
**close-only** unless the spec asks for more events; see *Calculation timing* above.

Confirmed OHLC retains the modeled **Opening**, high/low in the existing
AUTO order, close, calculation and optional AfterCalculation close sequence.
Default market requests match at the modeled opening and eligible
AfterCalculation close; high/low/close traversal updates their excursions.
Resting requests additionally match along the remaining continuous modeled
price segments. The earliest eligible hit is resolved before later hits;
trigger activation and newly eligible relationships retain
their causal cursor. Geometric fractions keep the original point's time
and identity rather than inventing intermediate timestamps.

Observed tick: the real price at its timestamp/sequence (**match** /
excursion). Sequence, when nonzero, must increase. Off-session **observed**
prints are still delivered and may fill an eligible live request. They make a
bar of their own, as bars outside the hours do in a run on bars, and the next
trading day goes on behind it. Those of a chart bar that has ended already are in
none (*The end of a chart's bar in a live run* above). Resting
triggers evaluate each actual print without interpolating between prints. A
print beyond a waiting limit fills it at that better price if it opens a bar or
is the first price the limit meets; a later print that jumps over the limit
fills it at the limit's own price.

Fed with finished bars a stream trades as the batch run does. Fed by prints it
has more prices at which something can happen, so it can trade another way than
the run on the bars that these prints make:

- What the program sends when it hears of a fill, or in a calculation in the
  bar, has its first turn at the next print. On a bar's way a market order waits
  for the next opening, or trades where the way stands with
  `order_rules.market_trades_on_the_way`, and an order at a price has its turn on
  the rest of the way.
- A child with `AfterArmPrint` has its first turn at the next print, too.
- A stop or a trail trades at the price of the print that reaches it, on a bar's
  way at its own level.
- A limit that needs `limit_fill_penetration_ticks` is asked for its distance at
  the first print of a bar, too. Behind its fill a child sees the print, on a
  bar's way the limit's level.
- The account looks at every print, on a bar's way at its corners, and in both
  behind every fill. An order that a print runs past unseen (`zero_level_unseen`)
  trades behind that look. The next print brings the first look at its fill, or this
  one does where the trail of its lot starts right here (`looks_after_each_lot`).
- With `AfterCalculation` orders at a price trade behind the closing
  calculation, too, on bars only market orders or, with
  `order_rules.priced_orders_on_close`, all of them.
- With `EachPoint` the program calculates at every print.

Quiet **tradable** interval with no prints: explicit **carried open** at that
interval’s tradable open, last known price (**match** if eligible), then
calculation if the script bucket completes. Nobody has traded at this price:
market orders and limits can fill there, while a stop, a stop-limit and a trail
wait for the next print, also a stop-limit whose stop has been met before. The
bar is flat at the last price, with zero volume. Configured **closed** spans,
the listed days off among them, synthesize neither bars nor matching points.

With `quiet_interval_bars = false` a quiet interval is no bar: no hook,
calculation, margin check or fill, and the next print opens the next bar. A
compiled Pine strategy runs this way. On a confirmed-bar stream, a supplied bar
counts even if its volume is zero, whatever the setting says.

The end of a bar built from prints is not a print. An order that is still
waiting there meets the next print or carried open, unless the run uses
`AfterCalculation`. Only an order of the account that waits trades there (*A margin
call that waits*).

`stream_advance_time(ms)` finishes elapsed intervals, ends a script bucket whose
trading is over by then, and raises the accepted time floor; it is not an extra
print. `stream_end(false)` invents no callback or fill. It calculates a pending
script bucket whose trading is over by the time that was told last, by the hours
and the listed dates, whether or not its last inputs had a print. `stream_end(true)`
may partial-finalize an existing forming observed input as well. Neither synthesizes
a missing input or completes a bucket whose session is still open.

On a confirmed-bar stream `stream_advance_time(ms)` says that nothing traded
up to `ms`. A slot that opened before that time is then no gap, and a bar that
opens before it is refused. The call makes no bar. It ends a script bucket whose
trading is over by then, as on a tick stream, and changes nothing else. Said
before the first bar, it can do more. With `quiet_interval_bars` the quiet
intervals up to it are bars there, too, and the run then takes prints alone: a
run on bars sets it to `false`. Declared series and a rate curve get no quiet
bar in any case.

The decision floor is monotonic (delivered event time, accepted input
completion, tick time, time-advance, the nominal end of a calculated script
bucket). A refused preflight does not raise it.
Birth compares to that immutable floor, not to a later lowered clock.

### Bars on which nothing trades {#native_engine_bars_together}

In a run over history the bars on which nothing trades go by together. The
program has its call at each of them and reads there what it would read on a bar
that is walked price by price. The report, the events and the digests are the
same too. There is no setting for it.

A bar is walked by itself where one of its prices has something to do: an order
can trade there, a trail moves, a loss limit is reached or money runs short, or
a bar of a declared series begins or ends with it. So is the first bar behind a
gap in the feed. So are the first and the last bar of each part of a trading day,
where a break in the hours parts it.

Every bar of a run is walked where somebody needs to hear of each input or each
price:

- the program overrides `on_native_input` (C: it fills `on_input`);
- it calculates at the prices on the way of a bar (`calculation` is
  `EveryModeledPoint`, `EachPoint` or `EachPointBeforeClose`);
- its report measures the equity at each of these prices, too (`report_every_look`);
- several inputs make one bar of the script, the run has prices inside its bars
  (`intrabar`), or each price of a bar is a point of its own
  (`exact_waypoint_execution`);
- the symbol has a table of price ticks;
- the run is a stream, or it records its state hashes;
- a declared series has `lookahead` or `gaps`, or it reads another feed than the
  run's own input;
- the run keeps every event (`event_retention = Full`) and its orders also trade
  on the close (`close_execution = AfterCalculation`).

In its call the program can send, move and take back orders and read its position
and its marked equity, and the bars go on together. Before any other question is
answered, the run writes down what the bars so far have left. So a bar with such
a question takes longer, and those behind it go by together again. An order counts
as such a question where the program has a call at the opening
(`on_native_bar_open`) or where orders also trade on the close.

## Stream limitations (current)

These are existing refusals, not implied future features:

- Mixed confirmed bars and ticks
- In-session gaps on a realtime stream that no `stream_advance_time` covers,
  and in the warmup of a stream with
  `Canonical` labels
- Source `calc_on_order_fills` enabled (the runner refuses it, declared or as an
  override, and the Pine host refuses a stream begin with it,
  `pine_strategy_host.cpp:615-619`). This is a
  **source-route** refusal, not a limit on the native hooks: `on_native_tick`
  and `on_native_applied` are delivered on a stream, and a native host's own
  `NativeRunSpec::calculation` is accepted there, where `EachPoint`
  recalculates per observed print
- Tick-driven input (`stream_push_tick` / `stream_push_ticks`) on a stream
  that declares a `NativeFxCurve`; confirmed bars and `stream_advance_time`
  run under one (see @ref native_engine_stream_fx)
- A timestamped FX series staged through the mutable setter ingress
  (`set_account_currency_fx_series`) on `stream_begin`. A compiled Pine
  strategy with the same account and quote currency leaves the series unused.
- Auxiliary/native security feeds, source magnifier/tail/probe/hash/trace
  setters, `set_input`, and Pine
  entry/exit/cancel commands — native hosts latch `Failed`
  (`UnsupportedSource`) before mutation
- Tick input (`stream_push_tick` / `stream_push_ticks`) on a stream whose
  spec declares `subscriptions`; confirmed bars carry those series, and
  `stream_advance_time` is taken
- A spec that installs `instrument_feeds` (installed whole at begin, with no
  realtime ingress), and a Pine source host holding a symbol feed or a
  recorded request series

A C host has the same stream and the same commands. Streaming needs no new
symbol — `strategy_stream_begin` and its family (`pineforge.h:867`) take
a `pf_strategy_t` from `strategy_native_host_create_v1` unchanged — and
`strategy_native_submit_v1` (`native_c_api.h:2920`) obeys the one legality
rule its C++ spelling does.

Rebuild strategy libraries against ABI 10. A module with the matching ABI
but without the native contract cannot take `--native-config`. The ABI
check refuses older modules first.

## Errors

| Situation | Host state | What to read |
| --- | --- | --- |
| Invalid spec at configure | `Failed` (`InvalidSpecification`) | `native_state().failure`, `last_error()` |
| Configure while `Ready` / `Running`; session-key change; run number ≤ high-water | `Failed` (`Contract`) | same |
| Timeframe args ≠ spec; unaligned/invalid bars; in-session stream gap | **Not** `Failed` if still `Ready`/`Running` | `last_error()`; `run` leaves `Ready`; `stream_*` returns `false` |
| Source command/setter during a run (before a run, a setter is staged) | `Failed` (`UnsupportedSource`) | `last_error()` names it; discard host |
| Exception from `on_native_bar` / `on_native_run_begin` | `Failed` (`CallbackException`) | discard host |
| Unexpected settlement/allocation/counter exhaustion after begin | `Failed` | discard host; no rollback promise |
| Submit/replace/cancel outside the allowed phase | throws; not a fill | command only from callbacks or between realtime inputs |
| Cooperative abort | `Failed` (`Aborted`) | reuse with `configure_native` using the same session key and a higher run number |

`last_run_status()` is not failure authority: it is 1 for every `Failed` above, but also after a
refused start. After a cooperative `Aborted` failure, `configure_native` can reuse the host with
the same session key and a higher run number. Other failures remain latched: subsequent `run`,
`stream_*` and `configure_native` calls refuse (`native host already failed`).

## C++ example

Complete host: fill every `NativeRunSpec` default that validation requires,
submit `Transact` / `Flatten` from the callback, query `physical_position()`.
Five UTC `24x7` five-minute bars, Unix ms, positive finite OHLC.

```cpp
#include <pineforge/native_host.hpp>

#include <iostream>
#include <variant>

namespace {

class NativeMarketExample final : public pineforge::NativeStrategyHost {
    int bars_ = 0;

    void on_native_run_begin() override { bars_ = 0; }

    void on_native_bar(const pineforge::Bar&,
                       const pineforge::NativeDecisionContext&) override {
        ++bars_;
        if (bars_ == 1 && physical_position().signed_units == 0.0) {
            submit_market({pineforge::order_action::Transact{1.0}, "native-open", ""});
        } else if (bars_ == 4 && physical_position().signed_units != 0.0) {
            submit_market({pineforge::execution::Flatten{}, "native-flat", ""});
        }
    }
};

pineforge::NativeRunSpec make_spec() {
    pineforge::NativeRunSpec spec;
    spec.identity.session_key = "native-guide";
    spec.identity.run_number = 1;
    spec.input_tf = "5";
    spec.script_tf = "5";
    spec.ticker = "MOCK";
    spec.tickerid = "TEST:MOCK";
    spec.type = "crypto";
    spec.currency = "USDT";
    spec.basecurrency = "ETH";
    spec.description = "";
    spec.volumetype = "";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.chart_timezone = "";
    spec.initial_capital = 10000.0;
    spec.point_value = 1.0;
    spec.account_fx = 1.0;
    spec.price_tick = 0.01;
    spec.slippage_ticks = 0;
    spec.fee_kind = pineforge::NativeFeeKind::CashPerExecution;
    spec.fee_value = 6.0;
    spec.close_execution = pineforge::NativeCloseExecution::NextEligiblePoint;
    spec.allowed_open_directions = pineforge::NativeOpenDirections::Both;
    spec.event_retention = pineforge::NativeEventRetention::Full;
    return spec;
}

const pineforge::Bar kBars[] = {
    {100.0, 102.0, 99.0, 101.0, 4.0, 0},
    {102.0, 103.0, 101.0, 102.0, 4.0, 300000},
    {103.0, 104.0, 102.0, 103.5, 4.0, 600000},
    {103.5, 104.0, 103.0, 103.5, 4.0, 900000},
    {104.0, 105.0, 103.5, 104.0, 4.0, 1200000},
};
constexpr int kBarCount = 5;

bool failed(const pineforge::NativeStrategyHost& host, const char* where) {
    const auto state = host.native_state();
    if (state.kind == pineforge::NativeLifecycleKind::Failed) {
        std::cerr << where << ": Failed code="
                  << static_cast<int>(state.failure.code)
                  << " op=" << static_cast<int>(state.failure.operation)
                  << " " << host.last_error() << '\n';
        return true;
    }
    return false;
}

}  // namespace

int main() {
    const auto spec = make_spec();

    NativeMarketExample batch;
    const auto setup = batch.configure_native(spec);
    if (setup.status != pineforge::NativeSetupStatus::Applied) {
        std::cerr << "configure: " << batch.last_error() << '\n';
        return 1;
    }
    batch.run(kBars, kBarCount);
    if (failed(batch, "run()")) return 1;
    if (batch.native_state().kind != pineforge::NativeLifecycleKind::Completed) {
        std::cerr << "run() not completed: " << batch.last_error() << '\n';
        return 1;
    }

    NativeMarketExample batch_tf;
    if (batch_tf.configure_native(spec).status != pineforge::NativeSetupStatus::Applied)
        return 1;
    batch_tf.run(kBars, kBarCount, "5", "5");
    if (failed(batch_tf, "run(tf)") ||
        batch_tf.native_state().kind != pineforge::NativeLifecycleKind::Completed) {
        std::cerr << "run(tf) " << batch_tf.last_error() << '\n';
        return 1;
    }

    bool accepted = false;
    bool filled = false;
    for (const auto& event : batch.native_events(0)) {
        if (!event.command) continue;
        if (std::holds_alternative<pineforge::native_order::AcceptedEvent>(*event.command))
            accepted = true;
        if (std::holds_alternative<pineforge::native_order::ExecutionAppliedEvent>(*event.command))
            filled = true;
    }
    if (!accepted || !filled) {
        std::cerr << "expected AcceptedEvent and ExecutionAppliedEvent\n";
        return 1;
    }
    if (batch.physical_position().signed_units != 0.0) {
        std::cerr << "expected flat book after flatten fill\n";
        return 1;
    }

    NativeMarketExample stream;
    if (stream.configure_native(spec).status != pineforge::NativeSetupStatus::Applied)
        return 1;
    if (!stream.stream_begin(kBars, 1, "5", "5")) {
        std::cerr << "stream_begin: " << stream.last_error() << '\n';
        return 1;
    }
    for (int i = 1; i < kBarCount; ++i) {
        if (!stream.stream_push_bar(kBars[i])) {
            std::cerr << "stream_push_bar: " << stream.last_error() << '\n';
            return 1;
        }
    }
    if (!stream.stream_end()) {
        std::cerr << "stream_end: " << stream.last_error() << '\n';
        return 1;
    }
    if (failed(stream, "stream") ||
        stream.native_state().kind != pineforge::NativeLifecycleKind::Completed) {
        std::cerr << "stream not completed: " << stream.last_error() << '\n';
        return 1;
    }
    return 0;
}
```

Intended path on this equal-TF feed, `NextEligiblePoint`: callback 1 accepts
`Transact{+1}` (no fill yet); the next bar’s modeled open is the fill;
callback 4 accepts `Flatten` while long; the next open closes. Acceptance
events and `ExecutionAppliedEvent` are separate rows in `native_events`.

Empty timeframe strings are also valid (`run(bars, n)` and
`stream_begin(bars, n, "", "")`). `"5"` / `"5"` must match the spec bytes.

## Native-only behaviour

Three behaviours of the native engine are native-only: a Pine Script strategy
has no call that chooses them.

- **Native-only: sizing at the match.** `SizeTime::AtMatch`, the default,
  defers sizing until the match. `SizeTime::AtAcceptance` sizes at the call.
- **Native-only: the price callback.** `resolve_execution_terms`
  (`native_host.hpp:897`) is consulted at every matching candidate and may
  return the fill price and the units. A `HostSized` request needs them; for a
  size that the kernel works out they are optional and have the last word. Its
  default is the kernel's own price with no units, so a host that does not
  override it fills as a bare host does.
- **Native-only: reversal to an exact target.** `native_order::ReverseTo`
  closes the opposite book and opens exactly the signed exposure it names, in
  one execution (see *Terms, reversal, precommit, FX curve* below).

## Terms, reversal, precommit, FX curve

The two const host hooks are present at the current host epoch,
`engine_script_run_v23` (`native_host.hpp:20`).
`resolve_execution_terms` sees read-only
candidate facts and returns a resolved price plus units for an unresolved
request: required for `HostSized`, optional for `Sized` and `ScopeFraction`,
whose units the kernel resolves first (see *Sizing without a host override*). Its default is the identity price with no units.

`validate_execution_precommit` (C: `on_precommit`) is the host's verdict. The
kernel asks for it once per execution ready to settle, before any physical
effect, and the view names the order: `view.definition` is always set.
Returning `Refuse` records a nonfinancial `HostPrecommit` rejection. The kernel
asks for the money after the host, and only `AdmitWithHostMargin` covers a
shortfall. An order above the highest price that it has from its call
(`order_rules.money_at_call`) is refused first, and the host isn't asked.
The run's own limits come after the host too (*Placement-time admission*): it
hears of an opening that they then refuse, and no verdict lifts a limit.
Neither a call that sends an order nor `inspect_current_execution` ever asks
for a verdict.

`ReverseTo` names an exact signed target exposure. Its receipt records target
units separately from `filled_working` turnover, so a reversal remains one
ticket and one settlement cycle. It needs a position on the other side when it
trades: with nothing there it ends with `MatchRejectReason::NoOppositeExposure`.
It is refused in a group (`InvalidGroup`): a
group takes units off its orders, and this one names where the position ends.
There a `Transact` of the units held plus the new ones turns the book. A
`HostSized{Open}` is sized once; later
candidate rematches may re-resolve price but not size. `CloseOpposite` uses the
existing whole-book Flatten path when it must close an absorbed roster.

A `Transact` that crosses the book closes the opposite position and opens the
rest on its own side, in one fill: 5 units against 3 held close 3 and open 2.
The order machine counts both parts in whole units, so nothing is left for a
second fill. The fill is charged for the units that it trades, and its
`filled_working` is the size of the request.

### What a host gets from a quantity

Every quantity request ends in exactly one terminal outcome, and no ordinary
quantity stops the run, nor does a sibling's share of it (last below).
A native close takes the oldest lots of its scope first
(`docs/native-settlement.md`, "Physical lots and quantities"). What a host sees:

- The book counts sizes in whole units of `1e-8`, in a signed 64-bit integer,
  with a `quantity_grid` as without one. That is room for about 92.2 billion
  units. An order that needs more, together with what is held and what waits to
  open, makes the unit larger: ten times, a hundred times and so on, up to one
  whole unit. For that every count of the book has to be a whole number of the
  larger unit: the lots and the sizes they opened with, their exits, the waiting
  orders and the step of a `quantity_grid`. Once a finer unit has room for all of
  them again, the next order brings it back. With `replace` the larger of the two
  counts. A preview (`inspect_current_execution`) leaves the unit as it found it.
- While the unit is larger than `1e-8`, each order that is sent and each fill
  counts all lots and orders of the book again. With many of them the run is
  slower for that time.
- A larger unit cuts no explicit size. `submit` and `replace` refuse a size that is
  no whole number of units with `RequestRejectReason::OffGrid`. Without a
  `quantity_grid`, one below the first unit gets
  `RequestRejectReason::InvalidQuantity`, and a close that names at least what is
  held is taken all the same. A size that the kernel works out itself, from money,
  as a fraction or for a margin call, is cut down to whole units.
- A close asks for what is held, however much it names. No market close, stop,
  target or trailing stop is refused for being too large, neither by `submit` or
  `replace` nor at its turn.
- An opening that has no room in any unit is refused, and the run goes on. This
  happens where a small lot or a small waiting order is no whole number of the
  larger unit, and from 2^63 whole units on. A turn needs room for what it closes
  and for what it opens. `submit` returns `Rejected` and `replace` returns
  `ReplaceRejected` with `RequestRejectReason::InvalidQuantity` (C:
  `PF_NATIVE_E_REJECTED` and `PF_NATIVE_REJECT_INVALID_QUANTITY`). No handle is
  issued. A replacement leaves the original order working.
- If an opening first exceeds the count at the match, the request ends with
  `MatchRejectReason::UnrepresentableQuantity`. So does an order that would lift
  the position it meets past the count: the position stays as it was and the
  run goes on. In C, current execution returns
  `PF_NATIVE_EXECUTED_MATCH_REJECTED`; the event carries the reason.
- A close that spans lots and ends inside one is one terminal fill. Its
  `closed_units` and `filled_working` are the size of the request, even where the
  doubles of its rows add up to a last bit more or less.
- A number nearer to what is held than one unit of `0.00000001` means all of it.
  A program can name what it holds by its own sum, `0.1 + 0.2`, or by the rest
  that it worked out, `3 - 1.0 / 3`, and the close leaves nothing open. This goes
  for a `HostSized` close, whatever its `grid_policy`, for a `CloseOpposite`, for
  a `Reduce` and for the preview. A number that means the oldest lots of a
  position closes these whole in the same way. What is held is the count of the
  lots or the sum of the sizes asked for: near one of the two is enough. A sum
  that the program adds up itself, one size after the other, means these lots,
  too. Each addition rounds, so with many large sizes it can stand a few units
  beside both. From 16,777,216 units on, four last bits of the number take the
  place of the unit.
  A number one unit or more above what is held is more than that.
- An order also ends where the sizes asked for end, not only where their counts
  do. It closes a lot whole when less than one unit of the book, or at most the
  `quantity_tolerance`, would stay of that lot, and it is over there when no
  more than that would stay of the order, by the counts or by the sizes as asked
  for. A close that ends inside a lot goes up to the next whole unit: what stays
  of the lot is cut down, not what is sold. A `quantity_grid` changes none of
  this. A size on the grid is a whole number of units, and one between two steps
  is cut as without a grid. A turn by a whole count opens what that count goes
  beyond the counts it closed; a turn by any other size opens what it goes beyond
  the larger sum, of the counts or of the sizes asked for, cut down. Where only last
  bits keep the units that an order takes of its last lot, or opens, from being a
  whole count, they are that count. An order pays
  for the units it trades, also where the tolerance ends it. So a
  host that closes by the sizes it sent, by their sum, by parts of them or by
  the position it reads is flat. From 16,777,216 units on, four last bits of the
  order's size are more than one unit and take its place. A rest of a few last
  bits can stay above four million units after thirds or tenths, and a few `1e-8`
  units where turns by round numbers and by own sums meet many partial closes.
- A quantity that can't be booked on the lots it meets is refused: a terminal
  `MatchRejectedEvent` with `MatchRejectReason::UnrepresentableQuantity` (C:
  `PF_NATIVE_MATCH_REJECT_UNREPRESENTABLE_QUANTITY`). Nothing moves and the run
  goes on. `execute_current` answers that event without throwing, and
  `inspect_current_execution` shows the refusal beforehand; only the second look
  of a `quantity_grid` is made at the fill alone. Ordinary decimal quantities
  don't meet it, because the book counts whole units: after open 1.5, `Reduce` 1.3
  and open 2.9, a `Reduce 0.2` sells exactly the rest of the first lot. What
  can still meet it is, for example, a size that the host first names at the
  match and that is less than one unit of the book, or, on a `quantity_grid`, a size
  that was the end of a lot at its call and is none at its turn
  (`docs/native-settlement.md` has the whole list). `Flatten` is never refused for
  a quantity.
- On a `quantity_grid` a close can still take a lot that ends between two steps: a
  `ScopeFraction` that comes to all that its scope holds takes it as it stands,
  unless its group has taken some of it, and a `Reduce` can end with any lot of
  its scope.
- `NativeRunSpec::quantity_tolerance` is the opt-in for a host that keeps
  decimal quantities, as a broker ledger does: a close that comes within it of the
  end of a lot ends there, and a small lot right behind goes along, so such a
  host's closes leave no dust. The fill reports the size of the request and pays
  for the units that it trades. A C host sets it in the `quantity_tolerance` tail
  of `pf_native_run_spec_ext_v1`. A script's book does not use it
  (`docs/native-settlement.md`, "Quantity tolerance").
- A fill acts on the group members standing at that turn, also on a trail that
  has not started. A market order is a member too. An exit waiting
  for its parent has no lot yet and receives no group adjustment. When the
  parent opens the lot, `Reduce{OwnerOpenedUnits{}}` starts with every unit
  it opened. `QuantityBoundEvent` reports those units as both the source
  and the remaining size, with no prior adjustment ids, pending total or deduction.
  What happens to the others of a group is what the order that traded names,
  whatever they name: `GroupEffect::Cancel` ends them with the fill that ends that order, and
  `GroupEffect::Reduce` takes the units of each fill off every one of them, whatever
  its side, also of one that the same price has reached. An order for
  everything has no units to lose, so a `Reduce` fill leaves it standing. With
  `order_rules.money_at_call` a refusal above the order's highest price ends the
  others of a `Cancel` group as its fill does. The
  cut changes the units and nothing else: the order keeps its place in the
  queue, and a stop-limit that has met its stop stays a limit.
  The deduction comes from the sibling's remaining units (a
  `ReservationReducedEvent`; C `PF_NATIVE_EVENT_RESERVATION_REDUCED`), or,
  for a standing sibling awaiting its size, into its pending total (a
  `DeferredGroupAdjustmentEvent`; C `PF_NATIVE_EVENT_DEFERRED_GROUP`), which
  its terms (`TermsResolvedEvent`) later take off the units they bind.
  The cut counts as the book does, in whole units: 0.3 less 0.27 leaves 3,000,000
  of `1e-8`, and less than one unit is nothing.
  For example, after open 0.5, open 1000.1 and a bound close of 1000, take one
  group of a resting `Reduce 1000`, a `Reduce 0.3` and a `ScopeFraction 1`. The 0.3
  leaves lots of 0.2 and 0.1, so the fraction has nothing left and ends, and the
  resting member keeps 999.7.
  A native request has one balance: when its group has taken all of it, the
  request ends with `CancelReason::Group` (C `PF_NATIVE_CANCEL_GROUP`), and
  its exit leaves the lot in the same step. The same word ends an order for
  everything whose last lot that fill closes, and an exit that waits and loses
  its parent to it, if the fill would have ended that exit as a member.
  `CancelReason::OwnerGone` is for what no group has ended, also for an order
  that has units left when its lots are gone.
  A cut too small for a `double` to show, beside a member or a pending total of more
  than 134 million units, leaves the number that the program reads as it was. The
  book counts it all the same, so an opening trades that much less.
  The fill stands, and the event says it took nothing: `actual_deduction` 0 with
  `after` equal to `before`, or `deferred_delta` 0 with `pending_after` equal to
  `pending_before` (it joins no chain), or `effective_deduction` 0 beside a
  positive `pending_total` and units above zero that stand. A C host reads the
  first two as
  `PF_NATIVE_EVENT_RESERVATION_REDUCED` and `PF_NATIVE_EVENT_DEFERRED_GROUP`
  rows whose `closed_units` is 0; its `TERMS_RESOLVED` row carries no
  deduction, so there it reads the absorption as the units that
  stand -- the fill, or the working row's remaining units -- beside the
  `DEFERRED_GROUP` rows it received.

### Sizing without a host override

`native_order::Sized` is the sixth `OrderIntent`: an opening whose size the
kernel resolves, so a bare host needs no `resolve_execution_terms` override to
buy a cash amount or a share of equity.

```cpp
no::Request request;
request.intent = no::Sized{no::Side::Long, no::EquityFraction{0.10}};
submit(request);                                  // 10 % of marked equity
```

`SizeBasis` supplies `CashValue{cash}` in account currency or
`EquityFraction{f}`, a fraction in `(0, 1]` of marked equity. The kernel
divides the money by the cost of one unit (`price * point_value * fx`)
and applies the quantity grid.

`SizeTime::AtMatch` (the default) converts at the match, with the FX rate in
force there. `SizeTime::AtAcceptance` converts at submit or replace, with the
FX rate in force at the call, and keeps those units until execution. Both mark
the current book at the sizing price.

The kernel keeps no fee back by default. Set `reserve_percent_fee`
(C: `reserve_percent_fee = 1`) and the money, a fixed amount or a share of
equity, is divided by `1 + fee_value / 100` when the run's fee is a percent.
With a fee of 0.1 percent, 5,000 at 100 then buys 49 whole units instead of 50.
Under every other kind of fee the switch does nothing.

Without a `quantity_grid`, both `ExecutionGridPolicy` choices cut the
decimal quotient down to whole units of the book. For example, 1000 at 300 buys
3.33333333 units, and 1,000,000 at 0.000004 buys 250,000,000,000 units, counted
in `1e-7`.
With a declared grid, `SnapToGrid` floors the units onto it. `ExplicitUnits`
keeps the literal quotient, which the ordinary terms gate refuses as
`InvalidTerms` if it is off that grid.

The floor is the largest whole count of steps at or below the quotient, and a
quotient of at least one whole step is never refused for being off the grid.
Its only tolerance is the engine's own on-grid predicate (`quantity_on_grid`,
about four ulp and strictly inside half a step): a quotient that misses a whole
count by its last bits alone is that count, so 0.3 at 0.1 buys three units, with
a grid or without. No proportional epsilon is applied: a floor that rounded
2.9999995 up to a full three units on a one-unit grid would book a quantity the
basis cannot fund.

At the candidate the kernel publishes the resulting units as the facts'
`RemainingUnits`, and a `resolve_execution_terms` override has the last word:
return your own units to replace the kernel's, or the default terms to accept
them. That holds for both times, so a host can also answer other units for an
order whose size was fixed at the call. Without a decision point at the call,
only `AtMatch` with `Resolved` can supply a size.
Without a host override, a missing size or a basis that is not
representable — not finite, not positive, or below one grid step after
snapping — is `MatchRejectReason::TermsUnresolved` at the candidate. An
`AtAcceptance` order with such a basis is taken at the call. An invalid
basis (`fraction` outside `(0, 1]`, `cash <= 0`) is
`RequestRejectReason::InvalidQuantityBasis` at submit. `Sized` requires the
`Independent` owner.

A kernel-sized opening settles as a signed book transaction on its declared
side, or through the `ReverseTo` and `CloseOpposite` shapes when the host's
terms name one — the same shapes a `HostSized{Open}` may name. The units are
the sized opening on the declared side: a `ReverseTo` closes the opposite
position and opens them, a `CloseOpposite` closes that many units of the
opposite book (the whole-book `Flatten` path when it consumes all of it) and
opens nothing. Both still require an opposite book
(`MatchRejectReason::NoOppositeExposure`), and a `CloseOpposite` claim larger
than that book is `InvalidTerms`.

#### The sizing price

`SizePrice` chooses the price the money is divided by.

- `Resolved` (the default) is the match price for `AtMatch`. For
  `AtAcceptance` it is the price of the moment, as it stands: neither rounded
  nor moved by slippage.
- `Signal` is the price of the moment moved by the run's slippage, up for a
  buy and down for a sale (`price ± slippage_ticks * price_tick`). A run with a
  `price_grid` then sets it on that grid, as `grid_rounding` says.
- `SignalOnTick` starts on the nearest tick of `price_tick` and moves by whole
  ticks of slippage. It needs no `price_grid`.

The price an order waits for plays no part. At 100, a fixed 100 of cash is one
unit for a buy stop at 102 and for a buy limit at 98. `Signal` and
`SignalOnTick` keep the price of the call on the request for either time, so an
`AtMatch` size converts at it however far the market has moved.

#### What a source adapter keeps

The Pine adapter sizes entries and orders at the call, at the price the order
would take, using the script's quantity and commission settings. Its
`strategy.default_entry_qty()` quote uses the same calculation. Both reserve fees only for a share of equity,
independently of the native `Sized` defaults.

For percentage exits the kernel resolves a `ScopeFraction` as `scope * fraction`,
which is not `scope * percent / 100`, and no field reconciles the association.
A script's percent is counted exactly instead: 33.3 percent of 1 at a step of
0.0001 closes 0.3329, the fraction 0.333 closes 0.333.
`order_rules.money_at_call` asks for an opening's money at its call and keeps the highest
price that the equity carries, as a script's order does; `ten_digit_money` rounds the
account's money to ten significant digits, as a script's account does. Both are off by
default.

#### Previewing a basis

`NativeStrategyHost::native_sized_units(sized, price, equity, fx)` is the
kernel's sizing calculation with the same fee reserve and grid policy
as the order, using the inputs you supply. It moves nothing
and freezes nothing. `nullopt` means the run is not configured or the basis is
unresolvable at those inputs: a non-positive money or denominator, or a
quotient below one step under `SnapToGrid` or below `1e-8` under either
policy when there is no declared grid. It cuts to `1e-8` also while the book
counts in a larger unit. A host that gates a command on its
quantity before it submits — an affordability check, a sibling reservation —
reads the number here instead of keeping its own copy of the conversion
(`tests/test_native_sizing_bases.cpp`, "sizing preview").

#### Placement-time admission

At submit or replace, a `Sized` opening with `AtAcceptance` is checked
against the block of a risk limit, `allowed_open_directions`, `max_abs_units`,
`max_open_lots` and the initial margin on the filled book. A size that does
not fit is refused whole, never cut down to the cap. A fixed `Transact` or an
exact `ReverseTo` target is accepted with its full size, and its fill is asked
for the money, or its call with `order_rules.money_at_call` (*The money at the
call*, under *Opening admission*).

When an order would open a lot, the kernel checks `allowed_open_directions`,
`max_abs_units` and `max_open_lots` against the proposed result on the book
at that turn. This includes market orders and waiting orders, even when
another order just traded at the same price. For example, from short one
with a cap of one, buying two can turn long one. Buying three would leave
two long, so the entire transaction is refused with `MaxAbsUnits`. The
short and any peers in the cancel group stay in place.

Any admission refusal at submit or replace returns
`RequestRejectReason::PlacementAdmission` (7) without creating a handle.
A refused replacement leaves the original order working with its priority
and children.

### Fractional reduces

`ReductionSize` gains `ScopeFraction{fraction, claim, basis}`, a fraction in
`(0, 1]` of the scope the reduce is bound to:

```cpp
no::Request exit;
exit.intent = no::Reduce{no::ScopeFraction{0.5, no::ScopeClaim::NetOfSiblings}};
exit.owner = no::BindOpening{opening, cycle};     // half of that one lot
```

The bound scope is the whole book for an unbound or book-bound close, the one
opening for `BindOpening`, and the live selected roster for `BindOpenings`.
`ScopeClaim::Gross` takes the fraction of that scope as it stands.
`ScopeClaim::NetOfSiblings` first subtracts the units already claimed by the
live sibling reduces bound to the same scope, so a 50 % fraction beside a live
5-unit sibling on one 10-unit lot claims 5 gross and 2.5 net. A close that is
written as a reduction and names units claims them for itself; a trail that names
units (`Transact`) claims none. Scope identity is
the request's own authority — opening handles, position cycles and cohort
handles — never a source identifier. A bracket child that is still waiting for
its parent has no scope and resolves only after the parent fill.

A native C++ host can submit or replace a `BindOpenings` close with either an
inline list or an external reader. The order core freezes the accepted handles
in canonical order. The continuation hash includes the same count and handles
in either form, both for the request owner (`hash_owner`,
`src/native_execution_consumer.cpp:2228-2265`) and for its authority (`hash_authority`,
`src/native_execution_consumer.cpp:2319-2371`). Two such closes share a sibling claim
only when their cycles and canonical lists match (`same_reduction_scope`,
`src/native_execution_consumer.cpp:2119-2160`). If a required handle cannot be read,
the hash or sizing call reports the failure without returning a partial result.
The host builds its opening observations from the supplied handles. C callers
pass them as an array of opening incarnation numbers in `owner_incarnations`
(`include/pineforge/native_c_api.h:2257`).

`ScopeBasis` chooses *when* the scope is measured. `AtMatch` (the default)
reads the bound scope as it stands at the matching candidate, so two 50 %
siblings executed in turn on one 10-unit lot close 5 then 2.5.
`ScopeBasis::AtAcceptance` freezes the scope's size when the request is
accepted — the placement-time live basis — so the same two siblings each keep
the ten they were placed against and close 5 + 5, and `NetOfSiblings`
subtracts live sibling claims from that frozen basis. The frozen basis sizes
the claim only; the live exposure still bounds what actually closes. When less
is held by then, the share stays the size of its order, and a fill in its group
comes off that size: a stop for all ten, in one group with a target that has
closed four of them, closes the six that are held. A
replacement is a new command and re-freezes against its own acceptance. A
request accepted with no measurable scope never becomes resolvable.
The share of a scope fixed at the call is the exact number asked for, as if the
program had named it (see *What a host gets from a quantity* above). So without a
declared step two halves of an odd count, or three thirds, leave nothing.

The resolution is `units = scope * fraction`, one binary64 multiplication: a
caller that spells its size as a percent converts percent → fraction itself,
because `scope * percent / 100` and `scope * (percent / 100)` are different
binary64 values. The result is floored onto `quantity_grid` like every other
engine quantity; a fraction that does not buy one whole step is
`TermsUnresolved`, and `fraction` outside `(0, 1]` is `InvalidQuantityBasis` at
submit. The one exception is a fraction that comes to all that its scope holds:
`fraction == 1` of the gross scope, "close it all". It takes that as it stands,
on the grid or not, unless its group has taken some of it. A scope net of
siblings' claims, or frozen at acceptance at a smaller total, is floored like any
other fraction.

The Pine adapter keeps its own percentage exit arithmetic;
`native_order` request, core and event values belong to `native_order_v9`.

### Source-layer boundary

Pine/generated hosts derive from `pineforge::source::PineStrategyHost`, which
derives from `NativeStrategyHost`; handwritten native hosts also derive from
`NativeStrategyHost`. The source adapter/scheduler hash domain is
`kSourceAdapterDomain` `pine_adapter.hpp:46`
(`"pineforge-source-adapter/v6"`). The public C ABI has a version of its own,
`PF_ABI_VERSION` 10.

The ownership switch is complete: the compatibility loop and the source
pending-order type are gone, and source commands trade on the same order machine.
The installed-header check removes `source/` and `compat/pine/`, then compiles
the declared native roots and native examples; its dependency files and `nm`
output are the evidence for this include boundary
(`scripts/check_native_include_independence.py`). The separately linkable
proof is `PineForge::kernel` — see *Building the kernel only* below.

The second runner module is a deliberately small example of those public
seams. It contains no Pine command calls, formula, or protected engine write:

```cpp
#include <pineforge/native_host.hpp>

#include <cstdint>
#include <optional>
#include <variant>

namespace {
namespace no = pineforge::native_order;

class NativeSelectedExample final : public pineforge::NativeStrategyHost {
    std::optional<no::RequestHandle> opening_;
    std::optional<no::RequestHandle> reversal_;
    std::optional<std::int64_t> opening_cycle_;
    int bars_ = 0;
    bool child_submitted_ = false;

    no::ExecutionTerms resolve_execution_terms(
            const pineforge::NativeExecutionTermsFacts& facts) const override {
        if (std::holds_alternative<no::RemainingDeferred>(facts.remaining)) {
            return {facts.default_resolved_price, 2.0, no::OpeningShape::Transact};
        }
        return {facts.default_resolved_price, std::nullopt, no::OpeningShape::Transact};
    }

    void on_native_bar(const pineforge::Bar&,
                       const pineforge::NativeDecisionContext&) override {
        ++bars_;
        if (bars_ == 1) {
            submit(no::Request{no::Transact{1.0}, "baseline-open", ""});
            no::Request open;
            open.intent = no::HostSized{no::HostSizedKind::Open, no::Side::Long};
            open.label = "sized-limit";
            open.trigger = no::Limit{101.0};
            opening_ = submit(open).handle;
            return;
        }
        if (!child_submitted_ && opening_ && opening_cycle_) {
            no::Request child;
            child.intent = no::Reduce{no::OwnerOpenedUnits{}};
            child.label = "bound-stop";
            child.trigger = no::Stop{99.0};
            child.owner = no::BindOpening{*opening_, *opening_cycle_};
            submit(child);
            child_submitted_ = true;
        }
        if (bars_ == 3 && opening_ && opening_cycle_) {
            no::Request selected{no::Flatten{}, "selected-flatten", ""};
            selected.owner = no::BindOpenings{{*opening_}, *opening_cycle_};
            const auto accepted = submit(selected);
            if (accepted.handle) {
                const pineforge::NativeCurrentExecution current{
                    *accepted.handle, pineforge::NativeCurrentPriceRule::NearestTick};
                const auto preview = inspect_current_execution(current);
                if (!preview.refusal &&
                    preview.settlement_readiness == pineforge::execution::Status::Applied) {
                    execute_current(current);
                }
            }
        }
        if (bars_ == 4 && !reversal_ && physical_position().signed_units > 0.0) {
            no::Request reverse;
            reverse.intent = no::ReverseTo{-1.0};
            reverse.label = "exact-reverse";
            reversal_ = submit(reverse).handle;
        }
    }

    void on_native_applied(const no::ExecutionAppliedEvent& event,
                           const pineforge::NativeDecisionContext&) override {
        if (opening_ && event.handle() == *opening_) opening_cycle_ = event.cycle_after;
    }
};

}  // namespace
```

This is the shape of
`examples/native/native_selected_strategy.cpp`. The accompanying runner test
executes it once in batch and once through `stream_begin` / `stream_push_bar` /
`stream_end`; its selected close uses the current-point preview only as a
readiness observation before `execute_current`.

An immutable `NativeFxCurve` is staged only while the host is Ready, after
`configure_native` and before a batch `run` or a `stream_begin`. Its parallel
timestamp/rate arrays must have equal length, strictly increasing timestamps,
and finite positive rates; an empty curve clears the staged value.
`account_fx` remains the fallback before the first curve point.

```cpp
pineforge::NativeFxCurve curve{{0, 900000}, {1.0, 1.01}};
const auto fx = host.configure_native_fx_curve(curve);
if (fx.status != pineforge::NativeSetupStatus::Applied) {
    // Read fx.validation; engine storage was not changed.
}
```

From C, `strategy_configure_native_fx_curve_v1` answers `-1` for every
refusal. `strategy_configure_native_fx_curve_ext_v1` answers the same and, when
the kernel judged the curve, also writes `pf_native_fx_curve_error_t` — the C
twin of `NativeFxCurveError`: `LENGTH_MISMATCH`, `NOT_STRICTLY_INCREASING`,
`NOT_FINITE_POSITIVE`, `ALLOCATION_FAILURE`, `WRONG_PHASE` — and the offending
point's index (0 for a length mismatch). A refusal of the C layer itself (a
NULL argument, a bad handle, a wrong layout) leaves both untouched.

#### Stream FX: the declared curve is the stream's FX epoch {#native_engine_stream_fx}

A curve declared through `configure_native_fx_curve` (C:
`strategy_configure_native_fx_curve_v1`) is the run's **FX epoch**: immutable
from Ready to the end of the run, refused with `WrongPhase` once the run is
Running, and named by the continuation identity before the first warmup bar. A
stream of confirmed bars takes the same rate at every price as a batch.
The last point's rate carries forward for as long as the stream lives.

Two limits are permanent parts of that contract, not pending work:

- **No realtime rate ingestion.** The epoch is fixed at begin. A host that
  learns a new rate ends the stream and begins the next one under the new
  curve; the two runs have different continuation identities, which is the
  point — a rate that arrived mid-run would retroactively be a different run.
- **Confirmed bars only.** Tick-driven input is refused on a stream that
  declares a curve (`"a declared native FX curve requires confirmed-bar stream
  input"`; the stream keeps running). On an observed opening print the tick
  callback can trade after the opening check and before matching. That
  input path cannot carry a declared curve.

The series of the mutable setter ingress (`set_account_currency_fx_series`,
the source providers' route) keeps its `stream_begin` refusal
(`"timestamped account-currency FX is not supported by streaming"`).
This refusal applies when the series is used for
conversion. A compiled Pine strategy whose account uses the chart's quote
currency starts with no broker curve even if the host has supplied one.

### Examples and the export macro {#native_engine_examples}

Both hosts on this page are built sources, not listings. They live under
`examples/native/` with one standalone, Pine-free host per feature family the
kernel exposes. Each includes only `<pineforge/native_host.hpp>` (or the
toolkit / module header over it; the two C hosts `<pineforge/pineforge.h>`),
links `PineForge::kernel`, and prints its
summary line — the one carrying `closed trades:` — only after every check of
its own has passed:

| example | demonstrates | the suite that pins the same surface |
|---|---|---|
| `hello_kernel.cpp` | the smallest complete host: one market entry, one flatten | `tests/test_native_example_batch.cpp` |
| `hello_kernel_c.c` | the same host from C, through `<pineforge/native_c_api.h>` | `tests/test_native_c_api.c` |
| `native_market_strategy.cpp` | batch and stream lifecycles; also the live runner's MODULE | `tests/test_native_example_batch.cpp`, `tests/test_streaming_l4d.cpp` |
| `native_selected_strategy.cpp` | `HostSized`, `BindOpening(s)`, `execute_current`, `ReverseTo`; also a MODULE | `tests/test_native_example_selected.cpp`, `tests/test_native_current_execution.cpp` |
| `native_bracket_strategy.cpp` | `submit_bracket` with three `FromOwnerFill` legs on a tick ladder — take-profit, stop-loss and a trail's arm threshold, each snapped `Directional` and asserted on the ladder (103.25, 98.00, 101.75); `PendingUntilArmed`, so the working rows go from 1 to 3 at the fill; the one-cancels-all group, whose take-profit fill cancels both siblings with `CancelReason::Group` | `tests/test_native_toolkit_bracket.cpp`, `tests/test_native_anchored_legs.cpp` |
| `native_sized_report_strategy.cpp` | `Sized{CashValue}` / `Sized{EquityFraction}` resolved by the kernel; `report_policy = KernelRecorded`, `report_open_position_at_end`, reading `fill_report` | `tests/test_native_sizing_bases.cpp`, `tests/test_native_report_truth.cpp` |
| `native_margin_strategy.cpp` | `NativeMarginModel` (initial gate, `native_liquidation_price`, a call that closes the whole position); `on_native_margin_call`, its `MarginCallEvent` and the closed row | `tests/test_native_margin_shares.cpp` |
| `native_calc_on_fills_strategy.cpp` | `NativeCalculationTrigger::BarCloseAndFills`, `on_native_recalculate`, `current_partial_bar`, `NativeOpenBarView::OpenOnly` | `tests/test_native_calc_timing.cpp` |
| `native_htf_strategy.cpp` | `declare_timeframe_subscriptions`, `on_native_timeframe_bar`, `native_series_bar`, `gaps`, a `LazyComplete` bucket | `tests/test_native_htf_subscriptions.cpp` |
| `native_trail_risk_strategy.cpp` | `Trail` with `TrailTicks`, `trail_state`, `native_working_requests`, `cancel_where`; `NativeRiskLimits::max_fills_per_day`, `native_risk_state`, `NativeRiskEvent` | `tests/test_native_risk_limits.cpp`, `tests/test_native_trail_state_l5k.cpp` |
| `native_price_grid_strategy.cpp` | Four configurations on a 0.25 ladder: raw against booked price per fill, a limit on its tick that stays in every one, a gap through a stop, the breakout that only the trigger grid reaches, and `GridRequiresPriceTick` | the private test `test_native_price_grid` |
| `native_price_grid_c.c` | The same four runs from C: `PF_NATIVE_SPEC_EXT_PRICE_GRID` through `strategy_configure_native_ext_v1`, fills read back from `strategy_native_events_v1` with the C++ host's numbers | `tests/test_native_c_api.c` |
| `native_risk_limits_strategy.cpp` | the money limits: `max_intraday_loss` as a percent of the day's opening equity, `max_consecutive_loss_days`, `max_drawdown`; `FlattenAndBlock` and the kernel's own flatten (`RequestOrigin::KernelRisk`, ticket `__kernel_risk__`); `CalendarDayInTimezone`, the next-day re-arm, the ledger per day | `tests/test_native_risk_limits.cpp` |
| `native_auxiliary_feed_strategy.cpp` | `NativeRunSpec::auxiliary_feed`: a `"5"` series over 15-minute inputs built from a 1-minute feed (`NativeSeriesSource::AuxiliaryFeed`), every bucket against its hand aggregation, routing by time, and the refusal without a feed (`SubscriptionWithoutAuxiliaryFeed`) | `tests/test_native_auxiliary_feed.cpp`, `tests/test_native_auxiliary_feed_stream.cpp` |
| `native_open_lots_strategy.cpp` | `native_open_lots(mark)` lot by lot and `native_marked_equity(mark)`; a FIFO partial reduce taking its share of the entry fee; the report accessors a host inherits; which report policy folds the extremes | `tests/test_native_open_lots.cpp` |
| `native_fee_reserve_strategy.cpp` | `Sized{CashValue}` from a JPY account on a USD-quoted instrument: `native_sized_units` and the fill both give 46 shares with `reserve_percent_fee` and 47 without. The host checks the commission of each leg (`ExecutionAppliedEvent::current_ticket`, `NativeOpenLot::entry_commission`, the closed row), and that the switch does nothing under `CashPerExecution`. | `tests/test_native_sizing_bases.cpp` |
| `native_fx_roll_strategy.cpp` | a `NativeFxCurve` staged with `configure_native_fx_curve` under a maintenance-only margin model: a restating point that is not a step, a 150 → 160 step that moves `native_liquidation_price` and brings a margin call at the new rate (its units, price, equity and requirement), and the same run without the step, which liquidates nothing | `tests/test_native_fx_curve.cpp` |
| `native_broker_hash_strategy.cpp` | the per-bar broker-state hashes (`set_broker_state_hash_recording`, `KernelRecorded`): one row per script bar in a batch and a stream; `hash_host_extension`, which moves every row and the scalar and no fill or continuation; replay and prefix closure within one driving; across drivings no shared row, the same closed rows and the same broker half (`broker_state_hash_from_execution_hash`) | `tests/test_native_report_truth.cpp`, `tests/test_native_host_hash_extension.cpp` |

```bash
cmake -S . -B build -DPINEFORGE_BUILD_EXAMPLES=ON
cmake --build build -j 4 --target example_hello_kernel
./build/examples/native/hello_kernel
```

All of them, each with its test. This builds the whole test suite as well:

```bash
cmake --build build -j 4
ctest --test-dir build -R '^example_'
```

`PINEFORGE_BUILD_EXAMPLES` (default OFF) builds each one as a standalone
executable and registers it as a CTest row that asserts two things: the host
exits 0, and it printed its summary line — `closed trades: [1-9]`; the market
host's line must also show a closed trade from its stream drive, the
selected host's pins its one host-sized opening of 2 units and its one
selected close, and the bracket, fee-reserve, FX-roll and broker-hash hosts'
lines pin their headline numbers: the three arm levels, the working rows and
the two group cancels; 46 against 47 shares and both commissions; the FX-roll's
margin call, its units and price, and none without the step; one hash row per
script bar, all of them moved by the extension, none shared between a batch
and a stream. CTest cannot assert both on one row (`PASS_REGULAR_EXPRESSION`
replaces the exit-code check), so every row runs its host through
`examples/native/run_example.cmake`, which fails on a nonzero exit, a signal or a
missing line; an example registered without a summary line is a
configure error. The `test_example_runner` row
(`scripts/test_example_runner.py`) proves the runner fails in each of those
ways and that no `example_*` row sets a property that would override its
verdict. Each example is compiled with `-UNDEBUG` after the build-type flags,
as every test target is, so an `assert()` added to one aborts its row instead
of compiling to a no-op under Release's `-DNDEBUG`. The `release` and `kernel`
profiles of `scripts/ci_verify.py` turn the option on, so every `example_*`
row runs in the gate both with and without the source layer compiled (their
`examples-assert-live` stage refuses a configure in which an example's
compile command leaves `NDEBUG` defined);
`scripts/check_native_include_independence.py` compiles every source there
against the installed headers with the source trees removed, the two C hosts
with the C compiler. The market and selected examples are also built, from the
same sources, as the MODULE targets the live runner `dlopen`s
(`native_market_example`, `native_selected_example`). Those two compiles take
`-UNDEBUG` too, and `examples-assert-live` checks them wherever the runner is
built: in the `kernel` profile beside the `example_*` executables, and in the
`native` profile, which builds no `example_*` target, for them alone. The
runner's own example module, `native_live_example`, built from
`runner/examples/`, also compiles with `-UNDEBUG`. It holds no `assert()`,
and the stage does not read it: it is not an `examples/native` source.

A host becomes such a module through one macro from
`<pineforge/native_module.hpp>`:

```cpp
PINEFORGE_EXPORT_NATIVE_STRATEGY(MyHost);
```

It defines `strategy_create`, `strategy_free`, `strategy_set_input`,
`strategy_set_override`, `strategy_set_magnifier_volume_weighted`,
`strategy_metrics_only_capability_v1`, `run_backtest`, `run_backtest_full` and
`report_free` — and no other C symbol.
Every remaining runtime export (`strategy_configure_native_v1`, the
`strategy_stream_*` family, `strategy_execution_contract`,
`strategy_initial_capital`,
`strategy_get_last_error`) is the engine's own; the generated `strategy_create`
references `pf_abi_version()` so a static link retains it. The host class must
derive from `NativeStrategyHost` and must not be `final`: the macro wraps it in
one derived class so the C boundary can write the presentation error string.

### Driving the kernel from C

A host that is not written in C++ does not subclass `NativeStrategyHost`: it
hands the runtime a callback table and gets the same kernel back.
`<pineforge/native_c_api.h>` (included by `pineforge.h`) is that surface —
46 additive `PF_API` symbols implemented in `src/native_c_host.cpp` by
`CCallbackHost`, a `final NativeStrategyHost` that forwards each existing
virtual to the table. No new virtual, no epoch bump, and nothing about the
established C ABI moves: the compiled-strategy runtime symbols and their
counts are untouched, and `scripts/check_c_abi_runtime.py` pins the new set as
a second, disjoint inventory. No epoch bump or reordering occurs: the borrowed
symbol-feed setter is an additive compiled-strategy runtime symbol, and
`scripts/check_c_abi_runtime.py` pins it alongside the established inventory.

```c
#include <pineforge/pineforge.h>

static int on_bar(void* user, const pf_bar_t* bar, const pf_native_decision_v1* at) {
    struct host_state* state = user;
    pf_native_request_v1 request = {0};
    request.struct_size = (uint32_t)sizeof(request);
    request.version = PF_NATIVE_API_VERSION;
    request.intent = PF_NATIVE_INTENT_TRANSACT;   /* or SIZED, REDUCE, REVERSE_TO, FLATTEN */
    request.intent_value = 1.0;
    request.label = "hello-long";
    strategy_native_submit_v1(state->handle, &request, NULL, NULL);
    return 0;   /* any other value ends the run */
}
```

The complete host is `examples/native/hello_kernel_c.c`, the C twin of
`hello_kernel.cpp`; it is built and registered as a CTest row under
`-DPINEFORGE_BUILD_EXAMPLES=ON` and prints the same `closed trades: 1`.

**Lifecycle.** `strategy_native_host_create_v1` returns an ordinary
`pf_strategy_t`: `strategy_configure_native_v1`, the whole `strategy_stream_*`
family, `strategy_get_last_error` and the read-only accessors all take it
unchanged, which is why streaming needs no new symbol. Release it with
`strategy_native_host_free` — not `strategy_free`, which does not own this
allocation. A batch run is `strategy_native_run_v1`; its report is released
with `strategy_native_report_free_v1`, because the unprefixed `report_free` is
one of the per-strategy exports the transpiler emits and is absent from
a runtime a C host links on its own.

**A run's report.** A report handed out belongs to the call that asked for
it, or it is empty, and a refused call never answers OK. The engine keeps the
rows of the last run it began, so `BacktestEngine::fill_report` — the one reader
behind `strategy_native_run_v1`, the native module wrappers and the
transpiler's `run_backtest` / `run_backtest_full` (`run()` then `fill_report`)
— publishes them only while the latest `run` or `stream_begin` call began
(reached `reset_run_state`). A call that did not begin (a begin outside
`Ready`, a refused bar array or run option, a calendar or timezone refusal, a
begin over a live stream) gets the empty report (every array `NULL`, every
count 0), overwritten and never freed. What such a call does to the handle
depends on why it was refused, and none of it is new. A begin on a handle that
is `Completed`, `Failed` or not configured, and a refused bar array or run
option, leave the lifecycle, the run identity and the retained rows as they
were. A calendar or timezone failure inside `begin_ready` (the begin proper)
comes after the consumed run-number high-water moved, and it fails the
lifecycle. A calendar or timezone parse failure at configure time comes
earlier, fails the lifecycle there, and leaves the high-water where it was. A
batch begin over a live stream, or a begin made from a callback, is a contract
failure that latches `Failed` (`Contract`, `Begin`; a generated source host,
whose preparation calls `configure` first, latches `Contract`, `Configure`),
so the stream cannot be driven on after it, although its snapshot stays
readable. A repeated `stream_begin` on a stream that is already realtime is the
exception: it is refused (`stream is already realtime`) before the begin is
admitted, latches nothing, and leaves the stream `Running`. A begun run publishes its `Completed`
report or partial rows on failure, except when `report_sink_failed` is latched: every later read
yields the empty report (every array `NULL`, every count 0), also after a sink failure at finish time
following an otherwise successful run. The run-failure latch retains status, code, arguments and message.
`strategy_native_run_v1` answers `PF_NATIVE_OK` only for a run that call carried to `Completed`
(the consumed run-number high-water moved) and `PF_NATIVE_E_RUN_FAILED` otherwise; the reason stays in
`strategy_get_last_error`, `strategy_get_last_error_code`, `strategy_get_last_error_args` and
`strategy_last_run_status` (1). A `Completed` handle runs again after a successful
`strategy_configure_native_v1`. Each run needs its own configure, with the handle's session key and a higher run number; a run call without it is refused with `native run requires configure_native before each run`. `strategy_stream_fill_report` is the explicit snapshot: the same
function asked for the rows' own owner, subject to the same sink-failure gate. A live stream's rows
survive a batch call refused over it, which reads empty, and the batch reader stays empty after
the snapshot until the next run call. A run call made from inside a running run's callback reads
empty the same way, while the outer run publishes its own rows when it ends, subject to
the same `report_sink_failed` exception.

**Commands.** `strategy_native_submit_v1`, `_replace_v1` / `_replace_ext_v1`, `_reprice_v1`,
`_cancel_v1`, `_cancel_all_v1`, `_cancel_where_v1` and `_execute_current_v1`
follow the kernel's existing legality rule: inside a callback, or between realtime inputs. A command issued
anywhere else answers `PF_NATIVE_E_STATE` and changes nothing — the kernel
throws there, and the C boundary contains that throw rather than letting it
unwind through the C frame. A rejected command names its
`RequestRejectReason` in the `reject` out-parameter:
`strategy_native_submit_v1` has always had one, and
`strategy_native_replace_ext_v1` is `_replace_v1` with the same parameter — a
second symbol rather than a wider signature, because this header's signatures
never change within a major version (the reason
`strategy_configure_native_ext_v1` exists beside `strategy_configure_native_v1`).
`_cancel_v1` needs no such spelling: its status is its reason.
`strategy_native_position_v1`,
`_working_len_v1` / `_working_get_v1` (the working view, copied out),
`_open_lot_count_v1(s, mark)` / `_open_lot_get_v1` (the open-lot snapshot,
copied out into `pf_native_open_lot_v1` — the C spelling of
`native_open_lots(mark)`, with the two strings borrowed until the next count
call, exactly like the working rows) and `_events_v1` read the run back; `_state_v1` reads the lifecycle and its typed
failure. `_cancel_where_v1` takes the text and a
`pf_native_request_field_e` (`PF_NATIVE_FIELD_COMMENT` / `_LABEL`): an
unknown selector is `PF_NATIVE_E_TAG` and a NULL text is
`PF_NATIVE_E_ARGUMENT`, because `""` is the text every request carrying no
such field matches.

**Reading the kernel back.** Eight accessors answer what the C++ host reads
off itself. Four of them are `std::optional` in C++, and `PF_NATIVE_ABSENT`
(1, a non-negative *outcome*, not an error) is the C spelling of that empty:
`strategy_native_partial_bar_v1` (`current_partial_bar()` — the bar so far
through the last path point consumed, absent in the bar's own close calculation, where the callback
already holds the complete bar), `_series_bar_v1` (`native_series_bar()` — the
latest completed bucket of a declared subscription, absent before its first
delivery and on every bar a `PF_NATIVE_GAPS_CLEAR` series publishes nothing on),
`_trail_state_v1` (`trail_state()` — activation, running best, current level,
absent when the handle is not a live trail) and `_liquidation_price_v1`
(`native_liquidation_price()`, which also writes NaN when it is absent). The
other four always answer: `_risk_state_v1` (the risk ledger, all zeros for a run
that declares no risk block), `_marked_equity_v1`, `_recalculations_v1` (the
driven and suppressed counts — the script bar's own close calculation is not
a recalculation, so a `BarClose` run drives zero) and `_continuation_hash_v1`.

`strategy_native_cancel_where_v1` is `cancel_where()`: it matches the text
the request carries in the field the third argument names — its **comment**,
what a group of requests can share, or its **label**, one request's own
identity — and answers how many of those it cancelled. `""` is the text a
request carrying no such field matches, so it takes the comment-less requests
rather than all of them; NULL is `PF_NATIVE_E_ARGUMENT`.
`strategy_native_declare_subscriptions_v1` is
`declare_timeframe_subscriptions()`: called from inside `on_run_begin`, it
replaces the `subscriptions` the extension staged, and anywhere else — or for
a list this run's input timeframe would refuse — it stages nothing and
answers `PF_NATIVE_E_STATE`.

**The request.** `pf_native_request_v1` is translated field by field into
`native_order::Request` and is never cast onto it. It carries the intent
(including `Sized`, with basis, side, time and grid policy), the trigger
(`Market` / `Limit` with `fill_through` / `Stop` / `StopLimit` / `Trail`, with
the tick spellings, the arm price and the seeded start of the running best),
the `FromOwnerFill` anchor, the
capacity, the owner relation with its incarnations and cycle, the group and
its effect, and the label and comment. The two anchored-leg knobs ride an
additive tail behind `PF_NATIVE_REQUEST_V1_BASE_SIZE` (`anchor_rounding`,
`visibility`), and later tails add the sizing detail, the trail seed, the
arm relation (`arm_first_match`, `arm_scope`) and the `batch`: the runtime accepts every
published length for the current version. A trailing stop only closes, also on
`PF_NATIVE_INTENT_TRANSACT`. On any other opening, and with a distance below 0,
`PF_NATIVE_TRIGGER_TRAIL` gives `PF_NATIVE_REJECT_INVALID_TRIGGER`;
`strategy_get_last_error` says why until the callback returns, and the run goes on. Where an anchored leg is armed is answered through
`pf_native_callbacks_v1::on_anchored_level`, the C route of
`resolve_anchored_level`, or left to the kernel's level.
A C host supplies an opening amount with `PF_NATIVE_INTENT_SIZED`. A closing
child uses `PF_NATIVE_INTENT_REDUCE` or `PF_NATIVE_INTENT_FLATTEN`; its arm
scope selects the owner's lot or the book. For the book it can also be
`PF_NATIVE_INTENT_HOST_SIZED`, whose units `on_close_units` answers at the match;
the other host-sized close is that of a roster (`PF_NATIVE_OWNER_BIND_COHORT`).

**The run specification.** `strategy_configure_native_v1` still takes the v1
spec. The fields added after it — report policy, the open-position row and
what the report measures, the price grid and its rounding, calculation timing and its recalculation
bound, the open-bar view, the generic margin model, higher-timeframe
subscriptions, the generic risk limits, and the later tails below — travel in
`pf_native_run_spec_ext_v1`, passed together with the base spec to
`strategy_configure_native_ext_v1`. It replaces
`strategy_configure_native_v1` rather than following it, because the kernel
configures each run exactly once: a second extended configure of a Ready
handle is refused without changing it. It does not carry `identity`, which the
base spec owns, or a field that no C spec can set, such as `session_kind`: the
table *The 1.0 C boundary* below names each of them.

Every enum-valued word of the two specs is a `uint32_t` word holding a
value of a C enumeration that names its kernel enumeration's values one for
one, each integer pinned by a `static_assert` in `src/native_c_host.cpp`.
The table lists the base words and the most common extensions. The risk
and intrabar settings name their C enumerations beside each field in
`native_c_api.h`.

| word | spec | C enumeration | values, the default first |
|---|---|---|---|
| `fee_kind` | base | `pf_native_fee_kind_e` | `PF_NATIVE_FEE_PERCENT`, `_CASH_PER_UNIT`, `_CASH_PER_EXECUTION` |
| `close_execution` | base | `pf_native_close_execution_e` | `PF_NATIVE_CLOSE_EXECUTION_NEXT_ELIGIBLE_POINT`, `_AFTER_CALCULATION` |
| `allowed_open_directions` | base | `pf_native_open_directions_e` | `PF_NATIVE_OPEN_DIRECTIONS_BOTH`; also `_NONE` (the zero word: a zero-filled spec admits no opening), `_LONG`, `_SHORT` |
| `report_policy` | ext | `pf_native_report_policy_e` | `PF_NATIVE_REPORT_HOST_RECORDED`, `_KERNEL_RECORDED`, `_KERNEL_RECORDED_AT_HOST_MARKS` |
| `report_options` | ext | `pf_native_report_option_e` | 0; the bits `PF_NATIVE_REPORT_EVERY_LOOK` (1) and `_ENTRY_FEE_WHEN_PAID` (2), which combine |
| `order_rules` | ext | `pf_native_order_rule_e` | 0; one bit for each `bool` of `NativeOrderRules`, which combine: `PF_NATIVE_ORDER_RULE_LIMIT_WITHOUT_SLIPPAGE` is `limit_without_slippage` |
| `price_grid` | ext | `pf_native_price_grid_e` | `PF_NATIVE_PRICE_GRID_NONE` (0), `_QUANTIZE_FILLS` (1), `_QUANTIZE_FILLS_AND_TRIGGERS` (2) |
| `grid_rounding` | ext | `pf_native_grid_rounding_e` | `PF_NATIVE_GRID_ROUNDING_HALF_UP`, `_DIRECTIONAL` |
| `calculation` | ext | `pf_native_calc_trigger_e` | `PF_NATIVE_CALC_TRIGGER_BAR_CLOSE` (0); the bits `_EACH_FILL` (1), `_EACH_STOP_WITH_FILLS` (4), `_EACH_POINT` (8) and `_EACH_POINT_BEFORE_CLOSE` (16), which combine; `_BAR_CLOSE_AND_FILLS` (1) is the first of them, `_EVERY_MODELED_POINT` (2) stands for `_EACH_FILL \| _EACH_POINT` and takes no other bit |
| `open_bar_view` | ext | `pf_native_open_bar_view_e` | `PF_NATIVE_OPEN_BAR_VIEW_COMPLETE`, `_OPEN_ONLY` |
| `event_retention` | ext | `pf_native_event_retention_e` | `PF_NATIVE_EVENT_RETENTION_WINDOW`, `_FULL`, `_COMMANDS`; a caller that does not send the word keeps `_FULL` |

A value outside its enumeration, or a bit that it doesn't name, is `PF_NATIVE_E_TAG` from
`strategy_configure_native_ext_v1`, and the handle stays unconfigured.
`strategy_configure_native_v1` has no boundary check of its own for the three
base-spec words: the kernel's validation judges them, and a bad one answers
-1 and leaves the host Failed with `PF_NATIVE_FAILURE_INVALID_SPECIFICATION`.
The kernel still fails a Ready handle under its Contract rule. The C boundary
refuses a Running handle without changing its state, including when a callback
calls it. It also refuses a Completed host's
`on_hash_extension` callback during a read-only hash query. A Completed handle or one Failed by a
cooperative abort may be configured for another run; the kernel judges reuse
constraints and can fail a refused reuse with `PF_NATIVE_FAILURE_CONTRACT`. An
Aborted handle is reusable with the same session key and a higher run number; a
handle whose configure call failed remains Failed and cannot be configured again.
The call has no typed out-parameters.

`strategy_configure_native_ext_result_v1` is the typed spelling of
`strategy_configure_native_ext_v1`: the same inputs plus two out-parameters
that receive the kernel's `pf_native_spec_error_t` / `pf_native_spec_field_t`
pair. With both NULL it is exactly `strategy_configure_native_ext_v1`. With
either set it also configures the next run of a Completed handle, or of one
Failed by a cooperative abort, as `strategy_configure_native_v1` reuses a
host, and it names a refused reuse: a changed session key
(`PF_NATIVE_SPEC_ERROR_SESSION_KEY_CHANGED_ON_REUSE`, field `SESSION_KEY`) or a
run number not above the highest the handle has run
(`PF_NATIVE_SPEC_ERROR_RUN_NUMBER_NOT_ABOVE_CONSUMED_HIGH_WATER`, field
`RUN_NUMBER`), each `PF_NATIVE_E_ARGUMENT`. That refusal latches a Completed
handle Failed with `PF_NATIVE_FAILURE_CONTRACT`; an aborted handle keeps its
abort and may be configured again. A Ready or Running handle, and one Failed
by anything but an abort, answer `PF_NATIVE_E_STATE` with
`PF_NATIVE_SPEC_ERROR_WRONG_PHASE` and nothing changes; success writes `NONE`
/ `NONE` and leaves the handle Ready. The third word appended with them,
`PF_NATIVE_SPEC_ERROR_ABORTED_HOST_NO_REUSABLE_RUN_SPEC`, is defensive: a
cooperative abort latches only while a run holds its spec, and the Failed
state keeps it, so no public call reaches it.

The `PF_NATIVE_RUN_SPEC_EXT_V1_POLICY_SIZE` layout adds the retained intrabar
path (`PF_NATIVE_SPEC_EXT_INTRABAR`) and the feed policies
(`PF_NATIVE_SPEC_EXT_FEED_POLICY`: slot labels, feed tolerance, forced path
order and abort reporting). It ends with `margin_liquidation_label` and
`margin_liquidation_comment`, which belong to the margin block. A caller with a
shorter struct has no such names, and its margin calls keep those of the run.
A caller cannot set a mask bit its struct has
no fields for: that is `PF_NATIVE_E_STRUCT`, exactly as the risk bit already
was.

The intrabar block is also what makes `on_sub_bar` reachable: only
`PF_NATIVE_INTRABAR_LOWER_TF` retains a finer feed, and only a retained feed
has sub-bars of its own. A `PF_NATIVE_SLOT_LABEL_FEED_TOLERANT` run keeps the
caller's own labels and delivers none.

`pf_native_request_v1` likewise has six published lengths now — base, plus
the anchored-leg tail (`PF_NATIVE_REQUEST_V1_ANCHOR_SIZE`), plus the
sizing detail (`PF_NATIVE_REQUEST_V1_SIZING_SIZE`): `size_price` (`SizePrice`:
`RESOLVED`, `SIGNAL`, `SIGNAL_ON_TICK`) and `reduce_basis` (`ScopeBasis`:
`AT_MATCH`, `AT_ACCEPTANCE`), plus the trail seed
(`PF_NATIVE_REQUEST_V1_SEED_SIZE`): `trail_best_seed` and
`trail_has_best_seed` (`Trail::best_seed`, where the running best starts),
plus the arm relation (`PF_NATIVE_REQUEST_V1_ARM_SIZE`), and the current one,
which appends `batch`.

`pf_native_working_v1` is the first **readout** with additive tails, and has
three published lengths: the base (`PF_NATIVE_WORKING_V1_BASE_SIZE`), that plus
`trail_has_arm_price` (`PF_NATIVE_WORKING_V1_ARM_SIZE`), and the current one,
which appends the anchor and the owner relation. `trail_has_arm_price` is the
request's own flag read back, so a trail with no arm price and one armed at
`0.0` — both of which read `p2` = 0 — are different rows. An anchored trail
reads back the spelling it was submitted with until its owner fills and the
arm installs the level. A readout owes its caller one thing an input does
not: the runtime writes it, so a caller sending an earlier length is filled
exactly that far and never past it, and any other length is
`PF_NATIVE_E_STRUCT`.

`pf_native_margin_call_v1` is a readout with two published lengths: the base
(`PF_NATIVE_MARGIN_CALL_V1_BASE_SIZE`), and the current one, which appends
`number`, `bar_time_ms` and `ticket`. A caller with the old size gets the old
fields.

The risk block (`PF_NATIVE_SPEC_EXT_RISK`) was the first **additive tail** in
this header. It appends `risk_*` fields — the two loss limits as a value plus
a percent flag, the two counts, the day basis and the breach action, each
limit opt-in through its own `has_` flag — past `reserved0`, which gave
`pf_native_run_spec_ext_v1` its second published length — beside
`PF_NATIVE_RUN_SPEC_EXT_V1_BASE_SIZE` (the layout this header first shipped,
defined as the offset of the first appended field rather than as a literal, so
it stays right on every target) — ending at `PF_NATIVE_RUN_SPEC_EXT_V1_RISK_SIZE`.
Each subscription row (`pf_native_subscription_v1`) carries `lookahead` and
`gaps` as `uint32_t` words holding a `pf_native_lookahead_e`
(`PF_NATIVE_LOOKAHEAD_AT_COMPLETION` / `_AT_FIRST_INPUT`) and a
`pf_native_gaps_e` (`PF_NATIVE_GAPS_HOLD` / `_CLEAR`) value, and may repeat a
`tf`: the rows are series instances,
delivered under their own index, and only their `authoritative_bars` are
shared. `gaps` occupies the word the row published as `reserved0` — a
reserved word every layout required to be zero — so the row's size and field
offsets are unchanged, a caller that zero-fills it keeps `PF_NATIVE_GAPS_HOLD`
(`barmerge.gaps_off`), and a value outside either enumeration is
`PF_NATIVE_E_TAG`.

A caller sending the base length keeps working unchanged and is refused with
`PF_NATIVE_E_STRUCT` if it sets the risk bit it has no fields for.
`tests/test_native_c_api_frozen_header.cpp`
configures a host from the frozen copy of the struct, so that acceptance is
executed rather than asserted.

The auxiliary finer feed (`PF_NATIVE_SPEC_EXT_AUXILIARY_FEED`) is the third
additive tail, behind the risk one and the intrabar / policy one:
`auxiliary_tf`, `auxiliary_bars`, `auxiliary_n`, a reserved word that must be
zero, and `subscription_sources` — an optional array of
`pf_native_series_source_e`, one word per subscription row, `NULL` meaning
every series is built from the input (the subscription row itself has no spare
word left, so the source rides beside it rather than in it). The event
retention (`PF_NATIVE_SPEC_EXT_EVENT_RETENTION`) is the fourth:
`event_retention`, a `pf_native_event_retention_e` word, and a reserved word
that must be zero. The quantity tolerance (`PF_NATIVE_SPEC_EXT_QUANTITY_TOLERANCE`)
is the fifth: one `double`, `quantity_tolerance`. The
unfilled order cap (`PF_NATIVE_SPEC_EXT_MAX_UNFILLED_ORDERS`), the quiet
intervals (`PF_NATIVE_SPEC_EXT_QUIET_INTERVAL_BARS`), the report options
(`PF_NATIVE_SPEC_EXT_REPORT_OPTIONS`), the moment of the account's rate
(`PF_NATIVE_SPEC_EXT_ACCOUNT_FX_AT_BAR_OPEN`), the rounding of money
(`PF_NATIVE_SPEC_EXT_TEN_DIGIT_MONEY`), the cost of a margin call
(`PF_NATIVE_SPEC_EXT_MARGIN_CALL_COVERS_COST`) and the order rules
(`PF_NATIVE_SPEC_EXT_ORDER_RULES`) share the last: one
`uint64_t`, `max_unfilled_orders`, then the 0/1 word `quiet_interval_bars`, the
word `report_options`, the 0/1 words `account_fx_at_bar_open`,
`ten_digit_money` and `margin_call_covers_cost`, and the word `order_rules`. Each
is read under its own bit. A caller that sets none of the seven bits runs under the
default cap of 100000, gets a bar for a quiet interval, has its report measured at the
closes, has each price take the rate of its own moment, has no money rounded, has its
margin calls cover their cost and has every order rule off. The struct
therefore has seven published lengths and the runtime accepts each:
`PF_NATIVE_RUN_SPEC_EXT_V1_BASE_SIZE`, `PF_NATIVE_RUN_SPEC_EXT_V1_RISK_SIZE`,
`PF_NATIVE_RUN_SPEC_EXT_V1_POLICY_SIZE`, `PF_NATIVE_RUN_SPEC_EXT_V1_AUXILIARY_SIZE`,
`PF_NATIVE_RUN_SPEC_EXT_V1_RETENTION_SIZE`, `PF_NATIVE_RUN_SPEC_EXT_V1_TOLERANCE_SIZE` (each the offset of the first field
of the tail behind it, not a literal) and the current `sizeof`; a caller is
refused with `PF_NATIVE_E_STRUCT` for a bit whose tail it does not carry, and
any other length is refused outright. A caller that does not set the
retention bit keeps `PF_NATIVE_EVENT_RETENTION_FULL`, so every caller
compiled before the tail existed reads back the record it always did; one
that does not set the tolerance bit keeps the exact settlement. A realtime stream appends later feed
bars with `strategy_native_append_auxiliary_bars_v1`, the C spelling of
`append_auxiliary_bars`: `PF_NATIVE_OK`, or `PF_NATIVE_E_STATE` for every
by-name refusal above with the reason in `strategy_get_last_error`.
`tests/test_native_c_api.c` runs the batch, the stream and each refusal from
pure C.

**The callback table.** Rebuild against ABI 10, set `version` to
`PF_NATIVE_API_VERSION` (2) and set `struct_size` to
`sizeof(pf_native_callbacks_v1)` to use all callbacks. The header also
defines four shorter lengths: the base (`PF_NATIVE_CALLBACKS_V1_BASE_SIZE`),
the hook table (`PF_NATIVE_CALLBACKS_V1_HOOKS_SIZE`), the policy table
(`PF_NATIVE_CALLBACKS_V1_POLICY_SIZE`) and the lot facts table
(`PF_NATIVE_CALLBACKS_V1_LOT_FACTS_SIZE`). The policy table receives the
decision's session tail. The lot facts table adds `reserved1` to signal
that the host reads `entry_commission` in the lot excursion facts.
The full table adds `reserved2` and allows `on_close_units` and
`on_precommit`. Shorter tables must leave those callbacks `NULL` wherever
present. Set both reserved fields to zero where present.

`on_margin_call` takes the event of a liquidation, directly behind `on_applied` of the same fill; `strategy_native_margin_call_v1` reads the whole call by its `ordinal`.
`on_recalculate` is
`on_native_recalculate`: every calculation of the run arrives there, tagged
with a `pf_native_calc_reason_e` and, for an `ORDER_FILL`, the applied
execution that caused it. Installing it **replaces** `on_bar` for every
calculation, exactly as overriding `on_native_recalculate` replaces the C++
default forwarding; leaving it NULL keeps the established contract where the
kernel forwards every calculation to `on_bar`. `on_sub_bar` is
`on_native_sub_bar`, delivered once per completed lower-timeframe sub-bar of
a retained lower feed.

`on_lot_excursion` supplies the favorable and adverse moves for a closing
lot. Like the other answering hooks, it returns a `pf_native_answer_e` to
select whose answer the kernel uses. To end a run, return a nonzero status
from an observation callback that returns an integer.

`on_execution_terms` can supply the settlement price, opening shape and
grid policy. The kernel checks opening margin at the fill, and at the call as
well when the call froze the size. `on_precommit` gives the settlement verdict
at the fill, and can cover a shortfall there. It is not asked at the call.

Installing `on_lot_excursion` at all is `owns_lot_excursions() == true`: the
consumer then stops sampling excursion at matched trigger
prices for the whole run and every closing row takes both magnitudes from the
hook — so a lot the hook declines gets the kernel's own zero magnitudes,
because nothing was sampled for it. The facts it is handed,
`pf_native_lot_excursion_v1`, end in an additive tail: `entry_commission`, this
closing slice's share of the entry fee in account currency (the C++
`ClosedLotExcursionFacts::entry_commission`). Only a table sent at the current
length receives it; one sent at an earlier length is handed the facts with
`struct_size` = `PF_NATIVE_LOT_EXCURSION_V1_BASE_SIZE`, which stops before it.

The owner of the excursions also says where each lot's opening fill sat on
its entry bar: `strategy_native_declare_opened_lot_entry_bar_mask_v1` is the
C spelling of the protected `BacktestEngine::declare_opened_lot_entry_bar_mask`.
It takes the lot's entry incarnation
(`pf_native_applied_v1::opened_lot_incarnation`), the whole entry bar and a
`pf_native_opened_lot_fill_point_e` — `ON_PATH` for a fill at a price the
bar's path reaches, `AFTER_PATH` for one at the bar's closing point — and the
kernel derives which ends of the bar the path had reached before the fill,
walking the bar in the run's own leg order (the spec extension's
`path_order`, the order the matcher walks; the open-proximity rule under
`AUTO`), and hands both flags back as
`pf_native_lot_excursion_v1::entry_bar_high_masked` /
`entry_bar_low_masked`. It is legal inside `on_applied` alone and
`PF_NATIVE_E_STATE` everywhere else. Being a member of the base rather than
of `NativeStrategyHost`, it is a row of the COVERAGE block's second list,
BASE-CLASS SEAMS (below). The entry-bar mask scenario of
`tests/test_native_c_api.c` reproduces the C++ witness
`tests/test_e6_entry_bar_mask_declaration.cpp` number for number.

**The 1.0 C boundary.** A C host drives the same kernel a C++ host does, and
where the C surface declares a field or a call it answers the C++ value
(`tests/test_native_c_api.c` and its C++ twins). It does not declare
everything. Every C++ capability the 1.0 C surface does not expose is a row
below, with its reason, the C route where there is one, and the row that fails
when the gap closes or the capability goes. This C surface ships in
v1.0.0 (v0.13.1, the last 0.x release, has no `native_c_api.h`), and 1.0
makes no C/C++ parity claim beyond the declared fields and calls, and none
for these rows. The checker rows are three kinds: a `[--]` row
of the header's **COVERAGE** block (one line per public member of
`NativeStrategyHost`, with its C spelling or the reason it has none), a named
exclusion in `ENUM_TWINS`, and a `C_V1_EXCLUSIONS` row. The last two live in
`scripts/check_native_c_api_surface.py`. A `C_V1_EXCLUSIONS` row fails when its
C++ declaration goes, or when its C spelling appears in the record it names
(each pattern also catches a suffixed or prefixed spelling), and the checker
fails when this table cites a row once too few or too many. A field of
`NativeRunSpec` that C can't set has a row under its own name; the checker fails
without it.

| C++ capability absent from the 1.0 C surface | reason, and the C route | checker row |
|---|---|---|
| `prepare_native_begin` | Offered once per begin with that begin's arguments (`NativeBeginArgs`: the bars, the timeframe literals, the magnifier settings, the stream facts, and the rich overload's inputs, symbol and opaque overrides). A C host supplies each of them itself: it declares its run with `strategy_configure_native_ext_v1` and begins in `on_run_begin`. | COVERAGE `[--] prepare_native_begin` |
| `inspect_current_execution` | The C++ preview carries the refusal, settlement readiness, account projection, closed rows' P&L and terms outcome. C has no such read; `strategy_native_execute_current_v1` applies the command. | COVERAGE `[--] inspect_current_execution` |
| `activate_current_stop_limit` | Meets the stop of one waiting stop-limit at the price its callback sees, where that price has reached it. A C host's stop-limit meets its stop at the next price that reaches it. | COVERAGE `[--] activate_current_stop_limit` |
| `submit_market`, `replace_market` | C++ conveniences that refuse a non-market trigger, capacity, owner, group, anchor or late-sized intent instead of dropping it. C has no market-only guard: the same request is `strategy_native_submit_v1` / `_replace_v1` with `PF_NATIVE_TRIGGER_MARKET` and a zero-filled struct. | COVERAGE `[--] submit_market`, `[--] replace_market` |
| `native_closed_rows_amended` | A C++ host that writes the kernel's closed rows names the first one it changed here. C has no write access to the rows, so it has nothing to name. | COVERAGE `[--] native_closed_rows_amended` |
| `native_aggregates_input_bars()` | Whether the configured run's script bars are buckets the kernel gathers from its input bars (`native_calendar::pairing_aggregates` of the pairing it resolved), since the adapter state consolidation. Its one reader is the Pine host, which re-dates a closed row onto the aggregated script bar TradingView reports; a C host reads the rows the kernel books as they are, and names both timeframes in its own spec. | COVERAGE `[--] native_aggregates_input_bars` |
| the deprecated `hash_source_extension` | Kept so an existing C++ subclass compiles; C has only ever had the current spelling, `on_hash_extension`. | BASE-CLASS SEAMS `[--] hash_source_extension` |
| `native_order_events`, `native_order_event_window_start`, `native_acknowledge_order_events` | The events of the orders in the order of their calls, with an acknowledgement of their own. A C host reads the events by their ordinal, with `strategy_native_events_v1`. | COVERAGE `[--] native_order_events`, `[--] native_order_event_window_start`, `[--] native_acknowledge_order_events` |
| the record of a host's own outputs (`declare_outputs`, `output_run_begin`, `output_bar`, `output_value`, `output_event`, `output_constant`) | A C++ host records values for each bar, values for the run and events of its own (`docs/outputs.md`). C reads such a record with `strategy_outputs_*` and can't write one. | BASE-CLASS SEAMS `[--] declare_outputs` and the five rows behind it |
| `ReplaceOptions` (`retain_trigger_state`, `keep_handle`, `keep_binding`) | Not in C yet. The C replace calls take no options word: a plain replace is available, and carrying the trigger state, the handle or a book binding across it needs C++. | `C_V1_EXCLUSIONS["replace_options"]` |
| `ExecutionAppliedEvent` beyond the fill | The event carries its definition (origin, label, comment, the request), the closed-row range it booked, the remaining units and allowance before and after, the execution scope and the whole cursor. `pf_native_applied_v1` carries the fill's prices, units, ticket, cycles, terminal reason and incarnations only; the rest is not in C. The C host receives `on_margin_call` right after that fill's `on_applied`. The applied event does not identify the liquidation or the range of rows booked by that fill. | `C_V1_EXCLUSIONS["applied_event_tail"]` |
| closed-row access by copy (`closed_trade_count()` / `closed_trade(i)`, `report_trade_count()` / `get_report_trade(i)`) | Closed rows are paged, and the C++ accessor returns a copy. C v1 still exposes no per-row accessor: a C host reads per-field values by index only, with numeric fields in a filled `pf_report_t` (the run's `strategy_native_run_v1` output, or `strategy_stream_fill_report`) and strings, the close cause and the entry incarnation by report index. | `C_V1_EXCLUSIONS["closed_rows_in_place"]` |
| the working request's whole definition (`NativeWorkingRequest::definition`) | `pf_native_working_v1` reads back the request's tags, levels, relation tail, origin, label and comment. It leaves out a reduce's size kind, claim and basis, the `Sized` block (side, basis, time, price, grid policy, fee reserve), `Limit::fill_through`, a host-sized request's kind and side, every `BindOpenings` handle past the first, the predecessor, root, priority, batch and kept binding, and the trail's seed. The batch and the seed are submission values (`pf_native_request_v1::batch`, `trail_best_seed`); the live ride is `strategy_native_trail_state_v1`. | `C_V1_EXCLUSIONS["working_definition"]` |
| `NativeDecisionContext::closes_session_day_open_ended` | The C decision carries the other three session-day facts (`in_session`, `opens_session_day`, `closes_session_day`). The fourth differs from `closes_session_day` only on a batch's final bar, for a host recomputing a batch whose last input is still forming; a C host's live edge is a `strategy_stream_*` stream, and the decision's session tail gives the calendar facts for a host that applies its own rule. | `C_V1_EXCLUSIONS["open_ended_session_day"]` |
| the rest of the callback contexts | The decision has no input interval, no source price time, no driver statistics and no quote origin ordinal (`NativeCurrentPointView::quote_origin_ordinal`). `on_input` gets the bar, its index and whether it completes a script interval, without the input or script interval; `on_tick` gets no sequence. | `C_V1_EXCLUSIONS["callback_contexts"]` |
| host-sized openings, and host-sized closes outside two shapes | The C surface accepts `PF_NATIVE_INTENT_HOST_SIZED` as the close of a roster or of a `WAIT_FOR_APPLIED` child with the book's scope, and refuses every other use as `PF_NATIVE_E_UNSUPPORTED`. A C host sizes an opening with `Sized`. | `C_V1_EXCLUSIONS["host_sized_opening"]`; the refusal is asserted in `tests/test_native_c_api.c` |
| `Limit::ignore_penetration` | Lets one limit trade at a touch in a run with `limit_fill_penetration_ticks`, and keeps its price cap. A C limit trades at a touch there only with `fill_through`, which lifts the cap as well. | `C_V1_EXCLUSIONS["limit_penetration"]` |
| `Request::fill_priority` | Among the market orders of one round the lower number goes first, across sides. Every C request carries zero, so its market orders go by `batch`, else in the order of their calls. | `C_V1_EXCLUSIONS["fill_priority"]` |
| the units answer of `resolve_execution_terms` | A C++ hook may replace the units that the kernel works out at the match. `on_execution_terms` answers only the price, the opening shape and the grid policy, and `on_close_units` is asked for a host-sized close and nothing else. | `C_V1_EXCLUSIONS["terms_units"]` |
| `ClosedLotExcursionFacts::account_fx` | The rate a closing row's P&L and excursion columns take, so an excursion owner answering in the row's currency converts at it. `pf_native_lot_excursion_v1` has no rate, so a C owner in an FX-converted run cannot. | `C_V1_EXCLUSIONS["excursion_fx"]` |
| folding any bytes into the broker-state hash (`hash_host_extension`'s `BrokerStateHashSink`) | A C++ override folds what it likes and may replace the default. `on_hash_extension` answers one 64-bit digest, which the kernel folds after its own bytes under a tag, so a C host's extended hash never equals a C++ host's own fold of the same state. | `C_V1_EXCLUSIONS["hash_sink"]` |
| `declare_opened_lot_entry_bar_mask` outside `on_applied` | The C++ seam has no phase rule; the C spelling is legal inside `on_applied` alone and `PF_NATIVE_E_STATE` everywhere else. | `C_V1_EXCLUSIONS["entry_bar_mask_phase"]`; the refusals before and after a run are asserted in `tests/test_native_c_api.c` |
| `NativeRunSpec::timeframe_undetected` | No C spec carries it and the base spec requires both timeframe literals, so a C run always names its timeframes. | `C_V1_EXCLUSIONS["timeframe_undetected"]` |
| instrument feeds (`NativeRunSpec::instrument_feeds`, `NativeSeriesSource::InstrumentFeed`) | Not in C. A C run spec installs no instrument feed and a C subscription row carries no instrument key, so a C host cannot read another instrument's bars through the kernel: `pf_native_series_source_e` leaves `InstrumentFeed` unnamed, and `pf_native_spec_error_e` / `pf_native_spec_field_e` name its refusals only so the translation stays exhaustive. `strategy_set_symbol_feed` and its three siblings in `pineforge.h` are the Pine source host's door (a bare host answers them `-1`), not a C host's. | `C_V1_EXCLUSIONS["instrument_feeds"]` |
| `NativeRunSpec::restart_periods_each_year` | Counts bars of several weeks or months anew in each year. A C run counts them once, through all the years. A C program that needs the yearly count builds these bars itself from single weeks or months. | `C_V1_EXCLUSIONS["restart_periods_each_year"]` |
| `NativeRunSpec::session_kind` | `"regular"` leaves a bar that opens outside the hours out of every declared series of days, weeks and months. A C run keeps such a bar in them. A C program that wants only the bars inside the hours leaves the others out of its input. | `C_V1_EXCLUSIONS["session_kind"]` |
| `NativeRunSpec::regular_hours`, `NativeRunSpec::extended_hours` | The hours behind the words `"regular"` and `"extended"` in a compiled strategy's `time` and `time_close`. They move no order and no bar of a native run, so a C program misses nothing. | `C_V1_EXCLUSIONS["regular_hours"]`, `C_V1_EXCLUSIONS["extended_hours"]` |
| run statistics through the inherited accessors (`net_profit()`, `open_profit()`, `open_trades_capital_held()`, `max_runup_percent()`, `max_drawdown_percent()`, `active_account_currency_fx()`, `max_contracts_held_all()` and its long / short siblings, `eventrades()`) | Live, C reads `strategy_initial_capital`, `strategy_current_equity`, `strategy_position_size`, `strategy_native_marked_equity_v1` and the raw realized accumulator through `strategy_net_profit_sum`. The remaining statistics come from a filled report's `pf_metrics_t`, whose drawdown and run-up are walked from the recorded curve; C has no maximum contracts held and no capital held. | `C_V1_EXCLUSIONS["inherited_statistics"]` |
| the request definition and cursor in `NativeExecutionTermsFacts` | The C terms view carries the intent and trigger tags. Its cursor carries the ordinal, effective time, `t`, interval index, provenance and phase. | `C_V1_EXCLUSIONS["hook_views"]` |
| the command events' payloads | `pf_native_event_v1` flattens the event kinds into one tagged record with each kind's documented fields. It drops the definitions and the rejected or attempted requests, the command surface, the authority before and after, the remaining, allowance and pending projections, the cause and receipt ids, the attempted terms and the terms' resolved input, the requested delta, prior adjustment ids and `ReplacedEvent::kept_handle()`. | `C_V1_EXCLUSIONS["event_payloads"]` |
| the command results (`SubmitResult`, `ReplaceResult`, `CancelResult`, `NativeCurrentExecutionResult`) | C returns the handle or the refusal, or a status, without the event ordinal; `strategy_native_execute_current_v1` returns the outcome's code, not the event. The event history (`strategy_native_events_v1`) is the route. | `C_V1_EXCLUSIONS["command_results"]` |
| `native_state()`'s staged spec and failure context (`NativeStateView::spec`, `NativeFailure::context`) | `pf_native_state_v1` carries the lifecycle, the failure's code, operation, discriminator and ordinal, and the phase facts, but not the spec or the failure's cause ordinal, recipient and cursor. | `C_V1_EXCLUSIONS["state_view"]` |
| `trace(name, value)` and re-declaring the bar-open hook | A C++ host can write report trace rows. C can enable tracing and read the report's rows. A C table fixes its bar-open callback at host creation. | `C_V1_EXCLUSIONS["host_minor"]` |
| the C++ library around the host | Spec and curve validation and digests (`validate_native_run_spec`, `normalize_native_run_spec`, the subscription and auxiliary-feed validators, `native_run_spec_digest` and the other digests, `validate_native_fx_curve`, `native_fx_curve_digest`); the input preflight (`preflight_native_inputs`, `native_bar_structurally_valid`); the calendar utilities of `native_calendar.hpp` (the civil-date pair `native_civil_date` / `native_civil_days` and `pairing_aggregates` among them, since the adapter state consolidation); the request helpers (`quantity_on_grid`, `market_request`); the module export macro of `native_module.hpp`; the run identity a `RequestHandle` carries. A C host validates by configuring (`strategy_configure_native_ext_result_v1` leaves the handle unconfigured on a refusal) and has no digest. The kernel's own machinery (`WorkingRequestCore`) is no host surface in either language. | `C_V1_EXCLUSIONS["library_facilities"]` |
| `native_toolkit.hpp` | Header-only C++ over the host's own commands: `submit_bracket` and its receipt, and the `OrderBook<Key>` id book. A C host writes the same commands itself: each bracket leg is a `strategy_native_submit_v1` with `PF_NATIVE_OWNER_WAIT_FOR_APPLIED` and a `PF_NATIVE_GROUP_MEMBER` group, answering its own refusal, and an id book is its own key-to-handle map over `_submit_v1` / `_replace_v1` / `_cancel_v1`. | `C_V1_EXCLUSIONS["toolkit"]` |

C hosts can set an anchored level with `on_anchored_level`, set price terms
with `on_execution_terms`, size a host-sized close with `on_close_units`, judge a
fill with `on_precommit`, declare a feed with
`strategy_native_declare_auxiliary_feed_v1`, and query order sizing through
`strategy_native_sized_units_v1`. Without `on_precommit` the kernel's own
admission stands.

**The same strategy through both surfaces.**
`tests/test_native_acid_composite.cpp` drives one Pine-free strategy through
many features in one run — a fee-reserved `Sized` entry, anchored
bracket legs on a price grid, a `keep_binding` re-issue, a trail in ticks, a
maintenance-only margin model and its liquidation seen through the open lots,
an FX step, a risk limit and its refusal, calc-on-fills, an hourly and an
auxiliary subscription, session-day flags, a partial close across lots and an
exact-sum close, a typed refusal, the magnifier counters, the kernel-recorded
report — in batch and in stream, and runs its C port
(`tests/test_native_acid_composite_c.c`, configured through the typed
`strategy_configure_native_ext_result_v1`) in the same process: every shared
ledger fact is identical, per-bar broker-state hash rows included, within one
driving mode (a batch and a stream record the same trades, fills, equity
curve, series deliveries and check points, and different hash rows, as the
driving-mode rules above say). What the C port cannot read is named family by
family: a non-mutating execution preview
(`inspect_current_execution`), the applied event's origin and label, a C
`ReplaceOptions` word (`keep_handle` / `keep_binding` / `retain_trigger_state`),
`closes_session_day_open_ended`
(the asymmetry the COVERAGE block records), the protected
`broker_state_hash_from_execution_hash` fold, and two C++ readouts with no C
field: `NativeCurrentPointView::quote_origin_ordinal` and
`NativeDecisionContext::driver_statistics`. `scripts/check_native_c_api_surface.py`
proves the block is exactly that class's public surface and runs as a source
guard in every `ci_verify.py` profile, so the list cannot silently go stale;
`scripts/test_check_native_c_api_surface.py` proves the guard can fail. A
second list, **BASE-CLASS SEAMS**, is the same census for the members of the
base a host is documented to call or override from its callbacks, opted in
one by one by a `@host-seam` line in `engine.hpp` or `native_host.hpp`: today the entry-bar mask
declaration and `hash_host_extension` (both spelled, the second as
`on_hash_extension`), its deprecated spelling `hash_source_extension`
(excluded: C only ever had the current spelling) and the six calls that record
outputs (excluded: C only reads them).

**Errors and hardening.** Every struct is tagged and size-prefixed
(`struct_size`, `version`); a mismatch is `PF_NATIVE_E_STRUCT`, an enumerator
outside its enumeration is `PF_NATIVE_E_TAG`, and neither mutates anything.
A C callback must not unwind; returning non-zero latches
`NativeFailureCode::CallbackException` (`PF_NATIVE_FAILURE_CALLBACK`, 5) and
the run ends `Failed`, readable through `strategy_native_state_v1`.
`tests/test_native_c_api_frozen_header.cpp` compiles a fixture against the
byte-frozen version 2 copy of the header in the private fixture set `native_c_api/v2` and
links it against the current runtime, so an unnoticed layout change shows up
as the refusal the header promises rather than as silent misreading.

**Events.** `strategy_native_events_v1` flattens `native_events()` into one
tagged POD: the nineteen `CommandEvent` alternatives, plus the driver point
and the account observation — the rows the run's retention keeps. A C host
under `PF_NATIVE_EVENT_RETENTION_WINDOW` acknowledges what it read with
`strategy_native_acknowledge_events_v1` (from `on_run_begin` with 0, then its
cursor) and reads where the window starts with
`strategy_native_event_window_v1`, the C spellings of
`native_acknowledge_events` and `native_event_window_start`. One kind named in the design is **not**
represented and never appears: a completed higher-timeframe bucket, which is
delivered through the `on_timeframe_bar` callback and never recorded in the
event history. Ordinals are non-decreasing rather than strictly increasing —
an applied execution and the account observation it produced share one — so a
page never ends in the middle of such a group and a poller can advance by the
last returned ordinal.

`NativeRiskEvent` is the nineteenth alternative and arrived after this
header froze, so it took a tag of its own past the two observations —
`PF_NATIVE_EVENT_RISK` (21) — rather than taking 19 and renumbering
`PF_NATIVE_EVENT_DRIVER_POINT` and `_ACCOUNT`. A reader compiled before it
skips it by tag, which is how any unknown tag must already be treated, and
only ever meets it in a run whose spec declares `risk` — a spec that reader
cannot write. The event names no request, because the block it opens is an
account fact: `incarnation` stays 0, `reason` is the
`pf_native_risk_limit_e` that breached, `price` is the observed value,
`raw_price` the limit it reached (already resolved against its basis equity
when the limit was a percent), `cycle_before` the risk day on the spec's own
day basis, `successor` the cursor's matching-point ordinal, and the cursor
fields are set. There is no new callback: the history is the delivery path,
so `pf_native_callbacks_v1` does not move.

### Known limits

These are contract, not pending work.

- **The FX curve is fixed at begin.** A confirmed-bar stream takes the same
  rate at every price as a batch. Tick-driven input cannot use a declared
  curve (@ref native_engine_stream_fx).
- **The precommit verdict is not previewed.**
  `inspect_current_execution` reports typed terms outcomes — facts about the
  proposed terms. `validate_execution_precommit` runs on the physical attempt.
- **A series finer than the input needs a declared feed.** Without
  `NativeRunSpec::auxiliary_feed` a subscription finer than `input_tf` is
  refused at configure rather than emulated. Another symbol is addressable
  only through a feed the host installs (`NativeRunSpec::instrument_feeds`,
  historical runs only); there is no chart-slice mapping.
- **TradingView's `request.security` rules are not reachable from a bare
  host.** The lookahead merge latch, the completion at the calling bar's end,
  Heikin-Ashi substitution, the range-start cut and `request.security_lower_tf`
  arrays are source-layer code, and none of them can change a
  subscription's buckets.
- **The adapter leaves eleven capabilities outside its declaration surface** — nine
  are native-only or adapter-policy (`price_grid` / `grid_rounding`, `risk`,
  `max_abs_units`, `max_open_lots`, `initial_margin_fraction`,
  `report_open_position_at_end`, `open_bar_view`, `auxiliary_feed`,
  `quantity_tolerance`) and two are adapter-hooks (`subscriptions` and
  `calculate_unfinished_period`) — each with its reason and a program that uses it, with the
  measurement that decided it: `docs/adr/0001-kernel-adapter-boundary.md`
  ("Kernel capabilities the Pine adapter does not declare") and
  `docs/design/native-feature-parity.md` §3.6 / §3.7.

### What still requires Pine compatibility to build

The standalone native host has no Pine decision path at runtime, and the
constructor/member cut has since landed: `engine.hpp` has **zero** references to
`IntradayCap` (`intraday_cap.hpp:10`), which lives in the adapter, and
`NativeStrategyHost` is zero-argument (`native_host.hpp:776`).

Nor is there a build-level one. The two source sets are disjoint:
`PINEFORGE_SOURCE_LAYER_SOURCES` (`CMakeLists.txt:93`) lists the
`src/source/` units. Only
`PINEFORGE_KERNEL_SOURCES` (`CMakeLists.txt:119`) goes into the archive that
`add_library` (`CMakeLists.txt:200`) builds as
`pineforge_kernel`. `libpineforge.a` still carries both sets when
`PINEFORGE_BUILD_SOURCE_LAYER` is ON, which is the default; the kernel archive
exists either way. The installed-header closure is clean too, which the
independence checker proves
(`ROOT_HEADERS` check_native_include_independence.py:392). See
`docs/adr/0001-kernel-adapter-boundary.md`.

### Building the kernel only

`-DPINEFORGE_BUILD_SOURCE_LAYER=OFF` (default **ON**) configures a build with
no source-adapter translation unit compiled at all:

```bash
cmake -S . -B build-kernel -DCMAKE_BUILD_TYPE=Release \
    -DPINEFORGE_BUILD_SOURCE_LAYER=OFF -DPINEFORGE_BUILD_TESTS=OFF
cmake --build build-kernel -j 4
```

The default build is unchanged: `libpineforge.a` still contains every kernel
object plus the source layer, and `PineForge::pineforge` still links a Pine
host. The kernel is a target of its own in both
builds:

```cmake
find_package(PineForge REQUIRED)
target_link_libraries(my_native_consumer PRIVATE PineForge::kernel)
```

`PineForge::kernel` (`libpineforge_kernel.a`) is built from
`PINEFORGE_KERNEL_SOURCES` with exactly the flags `pineforge` uses. It does not
mention the source layer at all — the rich begin bridge carries its host
overrides as an opaque `const void*` — so it links standalone;
`scripts/check_native_include_independence.py --kernel-archive` asserts that
with `nm` over the archive's defined and undefined symbols, with no whitelisted
symbol.

With the option OFF the build excludes, each with a CMake STATUS line:

- `src/source/*.cpp`, so `libpineforge.a` holds
  the kernel objects alone (equivalent to `libpineforge_kernel.a`);
- the installed `include/pineforge/source/` and `include/pineforge/compat/`
  headers, which would otherwise declare functions with no definition;
- every Pine-bound target: the corpus and bench strategies, the tutorial
  strategy, and the live runner's `runner/examples/strategy.cpp`
  (`native-market-example` and `native-selected-example` still build);
- every test translation unit that reaches a `pineforge/source/` or
  `compat/pine/` header, and the receipt-backed ABI rows whose pairing TU
  derives from `PineStrategyHost`. The remaining CTest rows all run.

A kernel witness therefore never shares a translation unit with its adapter
twin: the native half is source-free, the twin lives in a sibling
`tests/test_<feature>_twin.cpp` that the reach check drops, and what both need
sits in a source-free `tests/<feature>_fixture.hpp`. The feature suites follow
that split — `test_native_report_truth`, `test_native_htf_subscriptions`,
`test_native_instrument_feed` and `test_native_auxiliary_feed` each run kernel-only
with their twin beside them — so the kernel-only profile proves the kernel's
own features, not only the rows that happened to be source-free.

`python3 scripts/ci_verify.py kernel` is the profile that verifies the
kernel-only build (Release, live runner ON, tutorial OFF, source layer OFF);
the maintainers run it behind the required `pineforge/verify` status, and no GitHub job
does (`docs/ci.md`, "Where the full suites run"). The profile carries a **row floor**, its
number in the `PRIVATE_FIXTURE_PROFILE_FLOORS` ci_verify.py:830 table in
`scripts/ci_verify.py`: the count the kernel-only CTest set is
expected to run with the private overlay present, minus the pinned
private-fixture rows of `tests/private_fixture_rows.txt` it registers as SKIP
placeholders while the overlay is absent. The `ctest-floor` stage fails the
run when fewer rows
ran or CTest printed no count it can read, so a test TU that silently becomes
source-bound (or a filter that empties the suite) is a refusal rather than a
smaller green. A row counts only when its test ran to a verdict: a row CTest
skipped (`test_native_live_websocket` exits 77 wherever libcurl lacks
WebSocket support) or could not start is listed beside the count, in
`ci-logs/ctest-floor.log` and as `ctestSkipped` / `ctestNotRun` in
`ci-summary.json`, and never counted, so a row that stops executing fails the
floor as well. The `release` profile carries the same gate with its own row in
the table, so a row that leaves the default build fails CI too.
When a row lands, measure the profile again with the private overlay present and
edit the table; `--min-tests N` overrides the floor for one run
of any profile (`debug`, `sanitizers` and `native` carry no default floor).

### What the kernel-only archive still names

An audit of `strings libpineforge_kernel.a` for Pine / TradingView vocabulary
is now a gate:
`scripts/check_kernel_residuals.py --archive build-kernel/lib/libpineforge_kernel.a`
scans what a consumer LINKS and only that — the symbol table (`nm -C` over the
archive, defined and undefined, demangled) and the string literals (`strings -a`
over a copy whose debug information has been stripped with `objcopy
--strip-debug`, `llvm-objcopy --strip-debug` or the platform `strip -S`, and
exit 2 when the host has none of them) — so the verdict is the same in every
build type: a `-g` archive's DWARF names every block-scope local, every struct
member and every source path, and none of those is a residual surface. It
matches a fixed residual vocabulary against whole identifiers only: at least
three bytes, delimited by non-identifier bytes, so machine code `strings` prints
as `C0"TV"` is not a name. It reads the installed headers and the kernel's own
string literals as well. The vocabulary (an identifier containing `pine` other
than `pineforge`, `tradingview`, `barmerge`, `coof`, `pooc`,
`market_admission`, `calc_on_order_fills`, `process_orders_on_close` or a `tv`
segment, a `strategy()` parameter word, `syminfo`, `barstate`, the underscore
spelling of a Pine member, the camel-case `Tv` / `TV` spelling, a bare
`islastbar` / `isfirstbar`, `heikinashi`, `renko` or `tradingday`; a text
containing `strategy.<name>`, `ta.<name>`, `request.security`,
`barmerge.<name>`, a dotted `session.` / `barstate.` member, another Pine
namespace such as `timeframe.`, `input.`, `str.`, `math.`, `matrix.` or
`xloc.`, the word `Pine`, or a `__name__` label, where `<name>` is not a C/C++
file suffix — `ta.ema` is a call, `ta.hpp` is this project's header, and a
sanitizer build writes every source path into rodata as a real literal)
requires every match to be listed in the first column of the ADR's residual
tables — a name by its name, a text by its exact words, so a listed name never
covers a text that contains it — and every listed match to still be in the
archive, the installed headers or a kernel source literal. A row that says
"no archive symbol" is held to it, and the two counts the key line prints
(the rows the vocabulary reads) have floors in `scripts/ci_verify.py`
(`ADR_RULED_IDENTIFIERS_MIN`, `ADR_RULED_TEXTS_MIN`). The `kernel` profile runs it as the
`kernel-residuals` stage right after the build; every profile runs it as the
CTest row `test_kernel_residuals` (with the checker's own must-fail
self-tests). What remains is listed with its reason in
`docs/adr/0001-kernel-adapter-boundary.md` ("Residual TradingView-named
surface"); the short version:

- **Neutral spellings.** The kernel's public utility names are the neutral
  ones: `NumericMatrix` / `GenericMatrix<T>` (`matrix.hpp`,
  `generic_matrix.hpp`), `timeframe_time` / `local_hour` /
  `session_in_market` (`session_time.hpp`), `str_format` / `str_tostring`
  (`str_utils.hpp`) and
  `float_band_eq` … (`ta_compare_band.hpp`). The `Pine*` / `pine_*`
  spellings are exact deprecated aliases kept for generated code; the
  `pine_float_*` shim ships only with the source layer
  (`include/pineforge/source/pine_float_compare.hpp`).
- **Frozen pending-row field names.** The seventeen `pine_exit_activation_*`,
  `pine_frozen_market_instruction_*` and `pine_birth_reach` reflection
  strings, the seven `coof_*` (calc-on-order-fills), the
  three `pooc_*` (process-orders-on-close) and the seventy-eight
  `market_admission_*` names (the places of a source-layer admission journal
  that has been removed) belong to the frozen `pf_pending_order_v1_t` mirror, an
  append-only C ABI contract published by `strategy_pending_order_layout`.
  The kernel translation unit holds each reflection row — name, C type,
  offset, size — and never a value: the values are projected by the source
  layer alone, and a bare host's `strategy_pending_orders_len` is 0. The
  neutral view is `native_working_requests()`. Each family has its ADR row,
  listing every name, and the gate above holds the list.
- **Deprecated public spellings, removed for 1.0**
  (`docs/adr/0001-kernel-adapter-boundary.md`, "Deprecated public spellings" —
  a separate table, outside the residual section the gate parses, because none
  of these names is a symbol or a literal in the archive). The C ABI's
  `pf_equity_stats_t::sharpe_monthly` / `sortino_monthly` are spelled
  `sharpe_tv` / `sortino_tv` in v0.13.1, the last 0.x release: the same
  `double` at the same offset; in v1.0.0 the old spelling is gone, nothing an FFI consumer links or reads moved, and
  the serialized report key stays `sharpe_tv`. The standalone
  enumerators `exit_legs::Domain::FillRecalc` / `MagnifierFillRecalc` (the
  fill-recalculation re-entry pass) were also spelled `Coof` / `MagnifierCoof`
  in development builds (no tagged release has those two spellings); the whole
  class has been removed since. `test_removed_public_spellings` holds that
  each old spelling of the C fields fails to compile.
- **The ambient EMA seeding default.** `ta::EMA` seeds from its first finite
  input (`EmaSeeding::FirstValue`, the default) or from the simple average
  of its first `length` inputs (`EmaSeeding::SimpleAverage`, na for the
  warm-up window the way `RMA` and `SMA` warm up). A host names the seeding
  per instance, `ta::EMA ema(length, ta::EmaSeeding::SimpleAverage)`, and
  touches no global. `ta::ema_na_warmup_flag()` is the calling thread's
  ambient default (held in its runtime block: the thread's own, or the
  running pump's while one runs) that an instance naming no seeding latches
  on its first `compute()`; the Pine adapter raises it around one evaluation context,
  the way any host may. It is ruled in the ADR as
  a generic ambient indicator option (a mechanism the vocabulary gate cannot
  see); nothing in the kernel raises it.
- **Host-only modes behind frozen C setters.** `strategy_set_realtime_tail`
  and `strategy_set_probe_suppress_tail_logic` are the Pine source host's
  live-probe protocol. On a bare `NativeStrategyHost` the kernel's virtual
  seams `set_realtime_tail` / `set_probe_suppress_tail_logic` are accepted
  and inert, as the C setters always were on a native module: the C++ seam
  answers `false` ("no such mode here"), `last_error()` stays empty, and the
  run is byte-identical to one that never asked.
- **`request.security` in three feed-store messages.** The last_error texts
  of `set_native_security_feed` name the feature the frozen C export
  `strategy_set_native_security_feed` documents; the mechanism is the
  generic authoritative-feed store above.

## Runner JSON and command

`pineforge-live` is optional (`-DPINEFORGE_BUILD_LIVE_RUNNER=ON`, default
**OFF**). That option also builds `native-market-example` and
`native-selected-example`. Native modules
need `--native-config FILE` instead of `--input` / `--override` / `--syminfo`
(those flags are refused). The file is a strict JSON object: unknown and
duplicate keys fail; every listed key is required; there are **no**
environment defaults for spec fields. Omitted CLI clock/symbol flags take the
file. Explicit `--input-tf`, `--script-tf`, `--timezone`, `--session`,
`--chart-timezone`, or `--symbol` must equal the file.

Live report export uses immutable cumulative checkpoints at K, 2K, 4K, ...
committed inputs; `--checkpoint-interval K` selects the positive first
interval, default 1024. The input admission includes the serialized checkpoint
payload; the checkpoint then uses its own admitted transaction after the input
commit. A checkpoint failure is optional and published as a diagnostic.
Startup and recovery checkpoints use the same byte budget. Export starts at
the nearest verified checkpoint Q and reads C-Q tail deltas at cursor C,
plus one checkpoint and its witness snapshot. Missing or failed checkpoints
use full reconstruction. Export and restart verify the report chain only from
the checkpoint; `report --verify-full` verifies every committed report row.
Checkpoints do not serialize strategy state. A program in C++ still replays the
warmup and all committed inputs when it starts again; only the run of a converted
script has a [saved state](../../runner/README.md#the-saved-state). See the
[runner guide](../../runner/README.md) for the geometric read/storage bounds,
checkpoint validation and preparation costs.

`input_mode` is the CLI `--mode` (`bars` or `ticks`), not a JSON key.
Timestamps in the spec, warmup CSV, and JSONL are Unix milliseconds.

The file with every required key (optional numeric payloads are JSON `null`, not omitted keys).
Five more keys may be left out: `country`, `session_corrections` and `session_holidays` in
`instrument`, `limit_fill_penetration_ticks` and `closing_prints` in `execution`.
`closing_prints` is `false` (default), `"last"` or `"all"`, which sets `prints_at_breaks` as
well. `true` is `"last"` where the hours have no break; on others the run doesn't start with it
and asks for one of the two words. `0`, `1` and `2` say `false`, `true` and `"all"`.
`fee_kind` and `close_execution` are the C++ enumerator **names**.
`allowed_open_directions` is the numeric mask (`3` = `Both`; see
`NativeOpenDirections`).

```json
{
  "run": {
    "session_key": "native-guide",
    "run_number": 1
  },
  "clock": {
    "input_tf": "5",
    "script_tf": "5",
    "timezone": "UTC",
    "session": "24x7",
    "chart_timezone": ""
  },
  "instrument": {
    "ticker": "MOCK",
    "tickerid": "TEST:MOCK",
    "type": "crypto",
    "currency": "USDT",
    "basecurrency": "ETH",
    "description": "",
    "volumetype": ""
  },
  "execution": {
    "initial_capital": 10000,
    "point_value": 1,
    "account_fx": 1,
    "price_tick": 0.01,
    "slippage_ticks": 0,
    "fee_kind": "CashPerExecution",
    "fee_value": 6,
    "quantity_grid": null,
    "close_execution": "NextEligiblePoint",
    "max_abs_units": null,
    "max_open_lots": null,
    "allowed_open_directions": 3,
    "initial_margin_fraction": null
  }
}
```

Save the configuration as `native-run.json`. Warmup uses the configured
calendar. For this example, save one confirmed bar as `history-5m.csv`:

```csv
timestamp,open,high,low,close,volume
0,100,102,99,101,4
```

Save these subsequent bars as `events.jsonl`. The first callback occurs
during warmup; the opening and flatten orders fill on subsequent inputs.

```jsonl
{"type":"bar","bar":{"ts_open":300000,"o":102,"h":103,"l":101,"c":102,"v":4}}
{"type":"bar","bar":{"ts_open":600000,"o":103,"h":104,"l":102,"c":103.5,"v":4}}
{"type":"bar","bar":{"ts_open":900000,"o":103.5,"h":104,"l":103,"c":103.5,"v":4}}
{"type":"bar","bar":{"ts_open":1200000,"o":104,"h":105,"l":103.5,"c":104,"v":4}}
```

```sh
cmake -S . -B build-live \
  -DCMAKE_BUILD_TYPE=Release \
  -DPINEFORGE_BUILD_LIVE_RUNNER=ON
cmake --build build-live -j 4 --target pineforge-live native_market_example

build-live/bin/pineforge-live run \
  --strategy build-live/lib/native-market-example.so \
  --native-config native-run.json \
  --warmup history-5m.csv \
  --feed events.jsonl \
  --mode bars \
  --ledger orders.sqlite3 \
  --webhook-url https://receiver.example/order-actions \
  --name native-market
```

`--mode ticks` is the other input mode. Tick JSONL uses `ts` (Unix ms),
positive `seq`, `price`, `qty`. Confirmed-bar JSONL uses
`bar.ts_open` (Unix ms) plus `o,h,l,c,v`. `{"type":"time","ts":…}` says in both
modes that nothing more traded before `ts`: the next bar may then begin behind
a pause. Mixing modes is refused. `input_tf` can be any timeframe that a run
over history takes, months included.

Other CMake options (unchanged defaults): `PINEFORGE_BUILD_TESTS` ON,
`PINEFORGE_BUILD_TUTORIAL` ON, `PINEFORGE_BUILD_EXAMPLES` OFF (ON in the
`release` and `kernel` CI profiles), `PINEFORGE_ENABLE_SANITIZERS` OFF,
`PINEFORGE_STRICT_WARNINGS` OFF. The
runner also needs SQLite3, libcurl 8.14.1 or later and OpenSSL Crypto; its
[guide](../../runner/README.md#build) says how to get a libcurl that is new enough.

The C ABI query `strategy_execution_contract` identifies `NativeMarketV1`; the
runner then uses `strategy_configure_native_v1` to apply its versioned run
specification. `strategy_configure_native_fx_curve_v1` additionally stages an
immutable curve on a Ready native handle (or clears it with `n == 0`); invalid
pointer/size/phase/curve input returns `-1` without mutation. The legacy
`strategy_set_account_currency_fx_series` still stages a series on a native
handle while no run is active: a batch converts at it, `stream_begin` refuses
it (see *Stream FX* above), and a call during a run latches `Failed`
(`UnsupportedSource`). Prefer the C++ `NativeRunSpec` and `NativeFxCurve` shown here over
hand-maintaining either versioned C struct.

For enumerator payloads, pairing names, session grammar, and failure codes,
read the headers cited above.
