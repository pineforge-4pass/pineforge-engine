# Explicit Pine execution attachment and order priority

`PineStrategyHost::attach_pine_execution_adapter`
(`src/source/pine_strategy_host.cpp:1494-1501`) attaches the adapter and
enables the intraday cap. Calling `enable_pine_intraday_cap` alone only
enables the cap.

`OrderPriority` (`include/pineforge/compat/pine/order_priority.hpp:8-23`)
stores attachment and the retained-parent setting separately. The setting
defaults to true. Metadata named `flat_retained_child_fresh_parent_order`
sets it to true only for a finite positive value. Metadata does not attach
the adapter, and attachment preserves the supplied value.

The old two-order predicate and its incarnation tie-break substitution were
removed. For orders compared in the same round, `priority`
(`src/order_machine.cpp:234-240`) builds a key from the limit flag, side,
stop flag, price ordering and place. The round compares these keys in
`rounds` (`src/order_machine.cpp:1366-1377`).

## Pairing and regeneration

New codegen calls the fully qualified attachment method in the constructor,
before `strategy_create` returns and host metadata arrives:

```cpp
#if defined(PINEFORGE_HAS_EXPLICIT_PINE_EXECUTION_ADAPTER_V1)
    pineforge::source::PineStrategyHost::attach_pine_execution_adapter();
#elif defined(PINEFORGE_HAS_EXPLICIT_PINE_CAP_V1)
    pineforge::source::PineStrategyHost::enable_pine_intraday_cap();
#endif
```

The cap-only fallback is for older headers. Regenerate the source with the
paired code generator and rebuild it with the matching headers and archive.
Metadata alone cannot substitute for explicit attachment.

Rebuild every C++ consumer with matching current headers and archive. This lane
moved the class namespace to `engine_script_run_v4` (since advanced to <!-- verified HEAD -->
`engine_script_run_v21`); frozen v2/base38 and v3/f864 callers were its
compile/link rejection controls. The broker fingerprint domain and the stream
fingerprint version moved to 4 then, including priority attachment and
configuration. Prior hashes are not comparable. Public C functions, PODs and ABI/API versions are unchanged;
an erased handle still belongs to its creating module.

## Remaining native gap and evidence limits

Bare native execution retains the ordinary phase/sequence scan. An older child
visited while flat can still be skipped until a later pass, exposing a transient
position to the intervening close-time observer. This extraction added no
identity-bound child activation. The kernel has one since, the
`native_order::WaitForApplied` owner (`include/pineforge/native_order.hpp`);
this note does not re-measure the scan above against it.

Literal C++ controls preserve the old Pine price, quantity, timing and financial
assertions with explicit fixture attachment; they separately pin native metadata
inertness, exclusions, OCA, copy/reset/hash and current lifetime safety. Codegen
checks compile source only. None of them is TradingView parity evidence;
parity is measured separately ([the corpus gate](ci.md#tradingview-parity-the-corpus-gate)).
