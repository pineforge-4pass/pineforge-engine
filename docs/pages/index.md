# PineForge Runtime — API Reference {#mainpage}

> **Deterministic backtest and forward-execution runtime, validated
> trade-for-trade against TradingView.**

PineForge is a **C++17 engine** in two layers. The **kernel** matches triggers,
prices fills, sizes orders, books lots, settles margin and computes indicators,
time and session math — and knows nothing about PineScript or TradingView. The
**Pine adapter** reproduces TradingView's execution semantics on top of it, and
is what a PineForge-compiled strategy attaches.

That gives three front doors, all documented here:

1. **PineScript through codegen** — compile a `.pine` to a `.so` and drive it
   over the C ABI in `<pineforge/pineforge.h>`. This is the path the
   TradingView parity results measure.
2. **C++ against the kernel** — subclass `NativeStrategyHost` and describe the
   run in one `NativeRunSpec`. No PineScript, no codegen, no adapter.
3. **C against the kernel** — hand the runtime a callback table through
   `<pineforge/native_c_api.h>` and drive it from any language with a C FFI.

@note The Pine adapter's own headers (`<pineforge/source/…>`,
`<pineforge/compat/pine/…>`) are internal to the parity layer and carry no
stability guarantee. The kernel and native API headers — `native_host.hpp`,
`native_run_spec.hpp`, `native_order.hpp`, `native_toolkit.hpp`,
`native_c_api.h` and `pineforge.h` — are the surface this site documents and
the one a host programs against.

---

## Where to start

<div class="tabbed">

- <b class="tab-title">I'm new here</b>
  Start with the **[Lessons](@ref lessons)**. With Docker alone they lead from
  a first run on your own bars to a strategy of your own. To build from source,
  read **[Getting Started](@ref getting_started)** for the build, test
  and install steps, then **[Lifecycle](@ref lifecycle)** to understand handle
  ownership, then **[Tutorial: MACD](@ref tutorial_macd)** for an
  end-to-end working example.

- <b class="tab-title">I'm writing a native strategy</b>
  Read **[Native engine](@ref native_engine)** for `NativeStrategyHost`,
  `configure_native`, execution terms and the C ABI contract. Coming from
  PineScript, start with **[PineScript to native C++](@ref pine_to_native)** —
  every `strategy.*` builtin mapped to its C++ spelling and, where the 1.0 C
  surface has one, its C spelling, the runnable
  host that exercises each, and a six-feature strategy migrated end to end.

- <b class="tab-title">I'm integrating from CMake</b>
  Jump straight to **[Install](@ref install)** and
  **[CMake integration](@ref integration_cmake)**. Then skim
  **[ABI stability](@ref abi_stability)** so you know what you can rely on.

- <b class="tab-title">I'm calling from Python / another language</b>
  Read **[FFI from Python](@ref ffi_python)** — a ctypes mirror of
  the structs a backtest or stream harness exchanges — or jump to the
  **[Pure C](@ref examples_c)** or **[Rust](@ref examples_rust)** worked
  examples.

- <b class="tab-title">I'm connecting a realtime feed</b>
  Start with **[Historical to realtime streaming](@ref streaming)** for
  the warmup, ordered-trade, clock and report lifecycle, then run
  `tutorial/run_stream.py` against the bundled MACD strategy. The optional
  native C++ runner is documented in `runner/README.md`. To recompute
  `run_backtest_full` over accumulated bars in your own host instead, read
  **[ABI v4 live surface](@ref live_surface)**.

- <b class="tab-title">I'm analysing backtest results</b>
  Read the **[Trading metrics reference](@ref metrics)** — every
  `pf_metrics_t` field with units, NaN rules, and TV / quant-library
  validation status — alongside the
  **[Report schema](@ref report_schema)** for the surrounding
  `pf_report_t` layout and the equity curve. To read runs with a program of
  your own, take **[The result file](@ref result_file)**: everything that a run
  reports in one small file, with a reader in Python and one in C.

- <b class="tab-title">I'm a transpiler / backend author</b>
  Read **[Order execution model](@ref fill_model)** to follow an order from
  its call to its trade. Read **[Coverage](@ref coverage)** — the
  complete map of which Pine v6 surface this runtime owns versus what your
  codegen has to emit inline.

- <b class="tab-title">I want to contribute</b>
  Read `CONTRIBUTING.md` in the repository root for the workflow, the gates and
  the parity contract, or **[Contributing as an LLM](@ref contributing_llm)**
  if you are an agent working from a brief.

</div>

---

## Worked examples

End-to-end, runnable examples that go beyond the MACD tutorial.

**Driving a compiled strategy over the C ABI:**

| Example | Use case |
| --- | --- |
| [Tutorial: MACD on a made-up week](@ref tutorial_macd) | The 60-second backtest. Start here. |
| [Pure C harness](@ref examples_c) | One file, no Python, `dlopen` + run. |
| [Parameter sweep in Python](@ref examples_python_sweep) | Re-run one `.so` over a 2-D grid; sticky configuration; walk-forward variant. |
| [Multi-strategy harness](@ref examples_multi) | Load N `.so` files; rank by net PnL; a process for each worker. |
| [Magnifier on vs off](@ref examples_magnifier) | A/B comparison with all six distribution modes. |
| [Multi-timeframe (MTF)](@ref mtf) | `script_tf` switching, `request.security`, and the bars of a lower timeframe. |
| [Historical to realtime streaming](@ref streaming) | Warm on confirmed OHLCV and continue the same strategy on ordered trades. |
| [Calling from Rust](@ref examples_rust) | Idiomatic `libloading` wrapper with safe Rust types. |

**Driving the kernel yourself.** Every host under `examples/native/` is a
complete, self-contained program that checks its own results and is run as a
CTest row when configured with `-DPINEFORGE_BUILD_EXAMPLES=ON`
(`ctest --test-dir build -R example_`). They link `PineForge::kernel`
directly, so a Pine-layer symbol reaching one is a link error.

| Host | What it demonstrates |
| --- | --- |
| `hello_kernel.cpp` | The smallest complete host: subclass, describe the run, submit, read the trades. |
| `hello_kernel_c.c` | The same host written against the C API — a callback table, no C++. |
| `native_market_strategy.cpp` | One entry, one flatten, as both a standalone program and a loadable module; batch then stream. |
| `native_selected_strategy.cpp` | Host-sized openings, a child bound to one opening's cycle, a selected close, an exact reversal. |
| `native_bracket_strategy.cpp` | Anchored bracket legs placed before the entry has a price, on a tick ladder. |
| `native_sized_report_strategy.cpp` | Kernel sizing by cash and by equity fraction, and a kernel-recorded report. |
| `native_margin_strategy.cpp` | A per-side margin model, a solved liquidation price and a kernel-issued liquidation. |
| `native_calc_on_fills_strategy.cpp` | Calculation timing: recalculating on each fill, and the open-only bar view. |
| `native_htf_strategy.cpp` | Higher-timeframe series for a bare host, with and without gaps. |
| `native_auxiliary_feed_strategy.cpp` | A series *finer* than the run's input, built from an auxiliary feed. |
| `native_trail_risk_strategy.cpp` | A trail spelled in ticks, the working book, and a fill-count risk limit. |
| `native_risk_limits_strategy.cpp` | Account money limits, the kernel's own flatten, and the risk day. |
| `native_price_grid_strategy.cpp` | One strategy under four grid configurations on the same 0.25 tick. |
| `native_price_grid_c.c` | The same four runs from C, with fills read from the event history. |
| `native_open_lots_strategy.cpp` | The open book lot by lot, and who folds the equity extremes. |
| `native_fee_reserve_strategy.cpp` | A cash-sized opening that reserves its own commission, in a JPY account trading a USD-quoted stock. |
| `native_fx_roll_strategy.cpp` | An account-currency FX curve, and the margin call a step of it brings. |
| `native_broker_hash_strategy.cpp` | Per-bar broker-state hashes, with the host's own state folded into them. |

---

## API at a glance

The counts below describe the current API, including recorded outputs and the report sink.

The public C surface is **196 `PF_API` declarations** across the eight installed headers that declare any:

- `<pineforge/pineforge.h>` — **131**: 111 of the 127 runtime implementations (the other sixteen are declared in `execution_observer.h`, `selected_window.h`, `report_sink.h`, `memory_plan.h` and `bar_csv.h`) plus twenty
  per-strategy generated exports (`strategy_declares_bar_magnifier` only in a
  script that declares `use_bar_magnifier = true`, the three recorded-outputs exports only in a module that records outputs). This is what a compiled
  strategy `.so` exports and what a harness calls. Older modules lack the six
  opt-in checked-settings exports (repository guide: `docs/checked-settings.md`)
  and two execution-capability exports (`docs/strategy-capabilities.md`).
- `<pineforge/native_c_api.h>` (included by `pineforge.h`) — **46**: the other
  direction, where the host drives the kernel itself. Submit, replace, cancel,
  execute, read the book, read the lots. Additive: no symbol, struct or
  behaviour of the first set changes.
- `<pineforge/execution_observer.h>`, `<pineforge/selected_window.h>`, `<pineforge/report_sink.h>`, `<pineforge/memory_plan.h>` and `<pineforge/bar_csv.h>` —
  three, three, six, three and one: the sixteen of the 127 runtime implementations that
  `pineforge.h` does not declare. The first three each supply a version reader and a
  setter/query pair; the report-sink header also supplies the borrowed-fd
  setter `strategy_set_report_sink_fd_v1`, T-summary query
  `strategy_report_sink_summary_v1` and `pf_report_rows_take_v1`, the rows and recorded values of a
  report file as JSON.
- `<pineforge/selected_window_plan.h>` — three: the selected-window planner's version reader,
  `pf_plan_selected_primary_v1` and `pf_plan_selected_primary_with_days_v1`.

`<pineforge/result_file.h>` declares none. It reads [the small binary file](@ref result_file) that a run can leave: the
whole reader is in the header, for C99 and C++17, and needs no library.

`scripts/check_c_abi_runtime.py` pins both export inventories (127 and 46);
`scripts/check_native_c_api_surface.py` separately pins the host COVERAGE block.

| Group | Symbols | Reference |
| --- | --- | --- |
| Lifecycle | `strategy_create`, `strategy_free`, `run_backtest`, `run_backtest_full`, `report_free`, `strategy_closed_trade_entry_incarnation` | @ref pf_lifecycle |
| Streaming | `strategy_stream_begin`, `strategy_stream_push_tick`, `strategy_stream_push_ticks`, `strategy_stream_push_calculation`, `strategy_stream_advance_time`, `strategy_stream_end`, `strategy_stream_fill_report` | @ref pf_streaming |
| Live runtime | `strategy_request_abort`, `strategy_set_realtime_tail`, `strategy_set_probe_suppress_tail_logic`, `strategy_set_path_order`, the broker-state hash, the pending-order mirror, closed-trade id/comment/close-cause, position, initial-capital, equity and replay accessors — 28 default-off exports | @ref pf_live |
| Configuration | Inputs, strategy overrides, tracing, trade start, chart / symbol timezone, session, tick size, point value, numeric metadata, scalar and timestamped account-currency FX, and rates by pairs of currencies | @ref pf_config |
| Diagnostics | `strategy_get_last_error`, `strategy_get_last_error_code`, `strategy_get_last_error_args`, `pf_report_cache_stats` | @ref run_failure_codes |
| Version | `pf_version_get`, `pf_abi_version`, `pf_version_string` | @ref pf_version |
| Types | `pf_bar_t`, `pf_trade_tick_t`, `pf_trade_t`, `pf_report_t`, metrics, diagnostics, trace, equity, version, and `pf_magnifier_distribution_t` | @ref pf_types |
| Native kernel host (C) | `strategy_native_host_create_v1`, `strategy_native_run_v1`, the submit / replace / cancel family, the position, working-book, open-lot, event and state reads, the cohort and subscription calls, and `strategy_configure_native_ext_v1` / `_result_v1` | `native_c_api.h` |

A newly generated PineForge strategy `.so` includes 127 compiled-strategy runtime
`PF_API` symbols and 46 native-host symbols (44 `strategy_native_*` declarations and two
`strategy_configure_native_ext_*` declarations), alongside the per-strategy
exports described above, the toolchain
`std::piecewise_construct` symbol and, on Linux, C++'s `operator new`; no project-internal C++ symbol is exported — see
**[ABI stability](@ref abi_stability)** for the full guarantee.

---

## A 30-second taste

This snippet calls four of the twenty per-strategy exports generated by PineForge codegen, and the two
functions of the runtime that say whether the run has failed.
Compile it as part of the generated strategy module and link that module with
`libpineforge`; these symbols are not provided by the archive on its own.

```c
#include <pineforge/pineforge.h>
#include <stdio.h>

int main(void) {
    pf_strategy_t s = strategy_create(NULL);

    pf_bar_t bars[] = {
        {100.0, 101.0, 99.5, 100.5, 1000.0, 1700000000000LL},
        {100.5, 102.0, 100.0, 101.5, 1200.0, 1700000900000LL},
        /* ... */
    };

    pf_report_t r = {0};
    run_backtest(s, bars, sizeof(bars)/sizeof(*bars), &r);

    if (*strategy_get_last_error_code(s))   /* the script stopped in the middle */
        printf("the run failed: %s\n", strategy_get_last_error(s));
    else
        printf("%d trades, net %.2f\n", r.trades_len, r.net_profit);

    report_free(&r);
    strategy_free(s);
    return 0;
}
```

Build the generated strategy module with the repository recipe (or
`bash tutorial/run.sh`); a standalone `cc demo.c -lpineforge` link cannot provide
`strategy_create`, `run_backtest` or `report_free`.

---

## Every page on this site

**Getting going**

| Page | What it covers |
| --- | --- |
| [Lessons](@ref lessons) | With the ready image, from a first run on your own bars to a strategy of your own, and live. |
| [Getting Started](@ref getting_started) | Build, test, install and link. |
| [Install](@ref install) | What `cmake --install` puts where, and the package layout. |
| [CMake integration](@ref integration_cmake) | `find_package(PineForge)` in a downstream project. |
| [Tutorial: MACD on a made-up week](@ref tutorial_macd) | One strategy from `.pine` to a graded trade list. |

**Driving a compiled strategy**

| Page | What it covers |
| --- | --- |
| [Strategy lifecycle](@ref lifecycle) | Handle ownership, run reuse and report freeing. |
| [Configuration](@ref configuration) | Inputs, `strategy()` overrides, the bar magnifier, trace recording and the trade-start gate. |
| [Scratch tables](@ref scratch_tables) | Disk or bounded memory, the default admission policy, jailed host/HPO setup, typed resource failures and planned jail proof. |
| [Memory management](@ref memory_management) | How much memory a run can use: the controls, the fixed resident bounds, the scratch formula with a worked example, and what grows with bars, trades and open orders. |
| [Report schema](@ref report_schema) | `pf_report_t` field by field, including the equity curve. |
| [The result file](@ref result_file) | The small binary file with everything that a run reports: how to get it, two readers, the format byte by byte. |
| [Report sink golden vectors](@ref sink_vectors) | Byte-exact v1 streams and reader results for independent sink implementations. |
| [Run-failure codes](@ref run_failure_codes) | The stable code and typed arguments beside a failed run's text: the getters, the rules, every code, and the catalog and per-release diff each release publishes. |
| [Trading metrics reference](@ref metrics) | Every `pf_metrics_t` field: units, NaN rules, validation status. |
| [ABI stability](@ref abi_stability) | The append-only guarantee, and the internal C++ epochs behind it. |
| [Public contract](@ref public_contract) | What the version number promises: the C ABI, the native C++ API, the script ABI epoch, the C-surface boundary, and the pairing with codegen. |
| [ABI v4 live surface](@ref live_surface) | The default-off live accessors: abort, realtime tail, broker-state hash, pending-order mirror. |
| [FFI from Python](@ref ffi_python) | A ctypes mirror of the structs a backtest or stream harness exchanges. |

**Writing a native host**

| Page | What it covers |
| --- | --- |
| [Native engine](@ref native_engine) | The reference: lifecycle, run spec, request vocabulary, the C ABI contract. |
| [PineScript to native C++](@ref pine_to_native) | Every Pine builtin mapped to its C++ spelling and, where the 1.0 C surface has one, its C spelling, with a worked migration. |
| [Contributing as an LLM](@ref contributing_llm) | The repo map, the boundary invariants and the steps of a change, for an agent. |

**How execution works**

| Page | What it covers |
| --- | --- |
| [Order execution model](@ref fill_model) | An order from its call to its trade, and where a script and a program differ. |
| [The order machine](@ref order_machine) | The rules in full: the walk through a bar, the calls, the exits, the fills and the money. |
| [Market admission](@ref market_admission) | What is checked before an opening reaches the book. |
| [Exit-leg lifecycle](@ref exit_leg_lifecycle) | How the orders of an exit are made, put to sleep, moved and ended. |
| [Exit lifecycle reflection](@ref exit_lifecycle_reflection) | Reading an exit's prices back from the pending-order record. |
| [Bar magnifier](@ref magnifier) | Intrabar path synthesis and the six distribution modes. |
| [Timeframes](@ref timeframes) | Parsing, aggregation and session-aware bucketing. |
| [Multi-timeframe (MTF)](@ref mtf) | `request.security`, `script_tf` switching and the bars of a lower timeframe. |
| [Historical to realtime streaming](@ref streaming) | Warm on OHLCV, continue on ordered trades, keep one state. |
| `pages/quantity-intent.md` | The amount an exit asks for, next to the units it works with. |

**Coverage and worked examples**

| Page | What it covers |
| --- | --- |
| [PineScript v6 coverage](@ref coverage) | What this runtime owns, what codegen emits inline, what is out of scope. |
| [Pure C harness](@ref examples_c) | `dlopen` a strategy, feed it a CSV, print the trades. |
| [Parameter sweep in Python](@ref examples_python_sweep) | Re-running one `.so` over a grid. |
| [Multi-strategy harness](@ref examples_multi) | N strategies, ranked, a process for each worker. |
| [Magnifier on vs off](@ref examples_magnifier) | The A/B that shows what the magnifier changes. |
| [Calling from Rust](@ref examples_rust) | A safe `libloading` wrapper. |

---

## Project links

- Source: <https://github.com/pineforge-4pass/pineforge-engine>
- Issues: <https://github.com/pineforge-4pass/pineforge-engine/issues>
- License: Apache-2.0

@note PineForge ships as a **static library** (`libpineforge.a`). The
PineScript-to-C++ **transpiler** is a separate, source-available product (the PineForge Source License 1.2 from its release 1.3.0; release 1.2.0 keeps the PineForge Source License 1.1, and releases up to 1.1.0 the PolyForm Noncommercial terms they shipped with);
this runtime is what every compiled strategy `.so` links against, and it also
runs hosts written directly against the kernel with no transpiler in sight.
