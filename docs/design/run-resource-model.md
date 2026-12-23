# Resources for one generated batch run

The unit is one invocation of `Strategy.run` in an already built module.
The CLI calls it once, at `scripts/run_strategy.py:6185`. Exclude conversion,
compilation, the grader and other processes. Count a cold interpreter and
module load once per process. For a reused worker retain its starting resident
set, including allocator pools from earlier tasks.

The generated exports allocate the derived host, dispatch the simple or timed
overload on the caller's bars, fill a report and delete the host
(`pineforge_codegen/codegen/emit_top.py`, `_emit_extern_c`: `strategy_create`,
`run(bars, n, itf, stf, …)`, `run(bars, n)`, `fill_report` and
`strategy_free`). The overloads enter the consumer
under run scopes (`src/engine_consumer.cpp:422`, `src/engine_consumer.cpp:428`,
`src/native_order_link.cpp:20`). This adapter selects kernel recording at host
marks and windowed events (`src/source/pine_adapter.cpp:1137`,
`src/source/pine_adapter.cpp:1143`). Array presentation is the default;
the runner opts into the sink at `scripts/run_strategy.py:3487`. Arena
attachment is a separate choice. These three choices affect different terms.

## Inputs and units

Use the same run, options, window and binary for every measurement. The engine
and converter references below are for `20aa62748fdf` and `0ba0656c7357`
respectively. Paths beginning `pineforge_codegen/` are in the converter.

| Symbol | Source and meaning |
| --- | --- |
| `S`, `N`, `N0` | `bars` must mean executed **script** bars including warm-up for `S`. `N` is the effective input count, `N0` the count parsed before clipping. Read the two processed counts at `scripts/run_strategy.py:4112`; use `N=S` only for a proved one-to-one run. A generated chart, an origin cut, aggregation and a partial tail can change this relation. |
| `Fi`, `ci`, `zi` | Rows, extra double columns and presence of close timestamps (0/1) per installed physical feed. Include both auxiliary grids, native periods, instruments, recorded tapes, chart and FX. Take counts from the selected data and setters (`scripts/run_strategy.py:2326`, `scripts/run_strategy.py:3365`, `scripts/run_strategy.py:3424`). `feeds` identifies demand, not availability or row counts. |
| `T`, `O`, `K`, `E` | Closed rows, open-at-end rows, rows kept for output, equity points. Bind `trades` to the raw count before filtering; subtract `O` if included. Keep partial cuts separately. The CSV side count uses `trades_to_write` (`scripts/run_strategy.py:6239`, `scripts/run_strategy.py:6237`, `src/engine_report.cpp:658`): `2K`, not `T`. Ordinary equity charges `S`; selected storage (`scripts/arena_bound.py:244`) charges `W+1` for `W` selected bars and the anchor. Use actual marks for other policies. |
| `D`, `L`, `Q`, `R` | Distinct-ever ID components including empty, maximum encoded component bytes, distinct ordered pairs, and issued successor roots. Count unfilled, replaced and generated IDs too. `orders[].args` gives possible literals and expressions. With proved fresh-ID rates use `D ≤ distinct(literals ∪ {empty}) + S·I + I0`, `Q ≤ min(D², S·q + q0)` if opportunities are known, otherwise `D²`; `R ≤ S·r + r0` (`scripts/arena_bound.py:280`, `scripts/arena_bound.py:302`, `scripts/arena_bound.py:316`). A row ceiling needs applied fills × rows per fill plus fixed rows (`scripts/arena_bound.py:261`). `trades` does not bound `D` or `R`. |
| `J`, `A`, `H`, `P` | Configured static sites and instantiated runtime contexts together (`J`), supplied arena bytes (`A`), `arena_high_water` (`H`), system page bytes (`P`). The arena query reports high water and supplied size separately (`src/c_abi.cpp:1656`). Missing or unattached is distinct from a measured idle arena. |
| `w(X)`, `cap(v)`, `len(x)` | Target ABI `sizeof(X)`, allocated slots (including spare space), encoded bytes. Use 8-byte doubles and timestamps; examples with pointers assume LP64. Sum capacities for simultaneously live **owners**, count aliases once, and include old plus new during growth. Inline fields belong to the enclosing object. |

Rows prefixed **E** are exact payloads or counts from code given the indicated
inputs. **B** is a code bound with its preconditions. **M** needs measurement
because a population, layout, access pattern or resident fraction is unknown.
An exact payload does not imply exact RSS. In the input columns `rss` means
`peak_rss_bytes`, `H` means `arena_high_water`, `sec` means `run_seconds`;
other names are scanner fields or `bars` and `trades`. The five measurement
columns alone do not identify all the variables above. Preserve unknowns.

## Memory ledger

For phase `p` (load, install, execute, present, export), use:

```text
private(p) = runtime + conversion + owned feeds + engine + script + report + export
RSS(task)  = max_p [resident(private(p)) + mapped arena pages(p)
                    + other resident mappings(p) + resident shared code/data(p)]
AS(task)   = max_p [private reservations(p) + mapped windows(p)
                    + other mappings(p) + stacks and loaded images(p)]
backing(p) = claimed arena chunks(p) + independent scratch extents(p)
             + result stream(p) + totals and export files(p)
```

Evaluate each sum at the same instant within a phase. Adding individual maxima
gives a planning envelope only if each component has a bound. The backing
ledger describes storage, not another summand of RSS. Split each spillable
payload between owners, backing and cache as specified below. Count mapped
pages once even when they also have a file extent. Count code pages in process
RSS even when shared across workers; physical fleet usage needs a sharing
measurement. Do not infer AS from RSS.

### Runtime, input and conversion

| Term | Bytes and lifetime | Inputs | Evidence |
| --- | --- | --- | --- |
| M01 Process and libraries | Interpreter, imports, optional numerical library and its worker pools, loader, module code/rodata, linked runtime, locale/timezone tables, TLS and touched stack per thread. Fit a cold/warm intercept per build and import path; stack reservations and shared image sizes are platform dependent. | rss, `body_tokens` | `scripts/run_strategy.py:91`, `scripts/run_strategy.py:2768`, `scripts/run_strategy.py:4009`, `scripts/run_strategy.py:4921` |
| M02 Configuration and planning | Python parameter objects, encoded settings, input/override maps, receipt buffer, parsed manifest, provenance and optional full generated text. Include timestamp and entry lists proportional to planned feed and reference rows. Request files are read in pieces; none is held whole. Object sizes, strings and selected options vary. | rss, `bars`, `feeds`, `state` | `scripts/run_strategy.py:262`, `scripts/run_strategy.py:523`, `scripts/run_strategy.py:2347`, `scripts/run_strategy.py:3478`, `scripts/run_strategy.py:4948`, `scripts/run_strategy.py:5004`, `scripts/run_strategy.py:6111` |
| E01 Primary | `48N` for the ctypes array, or one preloaded owner. A tail extension briefly adds `48(N+1)` to the old array before rebinding. Synchronous pump and scheduler views add zero copied bars. | `bars` → N | `include/pineforge/bar.hpp:6`, `scripts/run_strategy.py:873`, `scripts/run_strategy.py:3374`, `scripts/run_strategy.py:3880`, `src/source/pine_scheduler_native.cpp:36`, `src/native_execution_consumer.cpp:13009` |
| E02 Packed conversion | No second copy of the rows. The reader in the strategy library takes pieces of at most 4,096 rows; each is hashed, selected and added to the one array of E01, which grows as rows arrive; charge its spare capacity too, up to an eighth. Without that reader pieces of at most 2,048 rows are parsed, and the array gets its size from a first count of the rows, unless there is a start or end bound or the file is a pipe. Charge each extra load separately. | `bars`, `feeds` | `scripts/run_strategy.py:3892`, `scripts/run_strategy.py:3926`, `scripts/run_strategy.py:4000`, `scripts/run_strategy.py:4015` |
| M03 Decoder overhead | For the reader in the strategy library one piece of 128 KiB of text and one of 4,096 bars. Without it input buffers, parser work arrays and transient masks of one piece, the 64 KiB piece of the row count and the text wrapper. The fallback packs each row as it is read. Only an auxiliary file from a pipe is held whole. Measure per piece by parser. | rss, `bars`, `feeds` | `scripts/run_strategy.py:2216`, `scripts/run_strategy.py:3919`, `scripts/run_strategy.py:3926`, `scripts/run_strategy.py:3981`, `scripts/run_strategy.py:4083` |
| E03 Extra caller arrays | Sum `(48+8zi+8ci)Fi` over bar feeds, `16Fi` per timestamp/value tape or FX array pair. Installed arrays coexist with E01. Magnifier chart installation holds `48Fchart` during its one setter. | `feeds`, `bars` | `scripts/run_strategy.py:2247`, `scripts/run_strategy.py:2367`, `scripts/run_strategy.py:3117`, `scripts/run_strategy.py:3465`, `scripts/run_strategy.py:3582`, `scripts/run_strategy.py:3657` |
| E04 Native owned copies | `48Fi` per native period; `(56+8ci)Fi` per owning symbol feed; `48Fchart` for the chart's own bars beside a finer input. The view setter contributes no copied payload. Include `48N` during an implicit chart-feed copy when installed, and two `8Fi` vectors of stamps and trade instants per period during setup. | `feeds`, `bars` | `src/engine_aux_security.cpp:142`, `src/engine_aux_security.cpp:306`, `src/engine_aux_security.cpp:340`, `src/source/pine_security_eval.cpp:2462`, `src/source/pine_security_eval.cpp:2545`, `src/source/pine_security_eval.cpp:2907` |
| E05 Auxiliary grids | Logical `2·w(size_t)·Nchart` per installed grid with ranges, and `48Fi` more for a copied one. A lent grid keeps no bars: E03 counts the caller's. Each offset column has its own owner. Count the first and finer grid even if sites share them. | `feeds`, `bars` | `include/pineforge/aux_finer_feed.hpp:39`, `src/aux_finer_feed.cpp:32`, `src/aux_finer_feed.cpp:75`, `src/aux_finer_feed.cpp:144`, `src/source/pine_aux_security.cpp:130` |
| B01 Feed windows | A small column fits its byte policy; otherwise the builder uses backing, a walk and possible lookup page plus projection cache. Projection slots ≤ `floor(bytes/page_bytes)`; charge work pages even at zero cache. Each installed recorded tape has `Fi·w(RecordedSeriesRow)` logical bytes, default projection budget 256 KiB. | `feeds`, `bars`, H | `include/pineforge/detail/feed_projection.hpp:28`, `include/pineforge/detail/feed_projection.hpp:183`, `include/pineforge/detail/feed_projection.hpp:459`, `src/source/pine_security_eval.cpp:2748`, `include/pineforge/cache_policy.hpp:361` |
| M04 FX, calendar and metadata | `16·sum(capacity in pairs)` across caller, chart and run FX curves, plus session pairs, day partitions, holiday, symbol facts, correction strings, period lookup and timezone caches. Include temporary replacements; counts depend on the calendar and routing, not only `S`. | rss, `feeds`, `bars` | `scripts/run_strategy.py:1226`, `include/pineforge/source/pine_strategy_host.hpp:2405`, `src/native_execution_consumer.cpp:4215`, `src/source/pine_security_eval.cpp:1915`, `src/source/pine_security_eval.cpp:2588`, `src/source/pine_strategy_host.cpp:4374` |

For a binary mapping use `page(x)=P·ceil(x/P)` and charge
`page(48Fi+header)+(ci+zi)·page(8Fi)` per full mapping in AS. For RSS use
the pages actually resident, or the full amount as a conditional upper charge
(`docs/design/arena-bound.md:577`). Do not round every heap vector as though
it were a distinct mapping. CSV conversion and a borrowed binary view have
different peaks.

### Backing store and private staging

Use the [arena derivation](arena-bound.md#storage-derivation) only for its
specified population and storage users. It is a sizing calculation, not an
inventory of all objects allocated in this revision. In particular the old
adapter tables remain allowances (`docs/design/arena-bound.md:339`).

| Term | Bytes and lifetime | Inputs | Evidence |
| --- | --- | --- | --- |
| E06 Equity records | `24E` logical bytes, once. Selected capture transfers its writer. Without streaming the vector and exported copy are separate allocations below. | `bars`, H | `include/pineforge/metrics_stream.hpp:17`, `src/engine_report.cpp:1885`, `src/native_execution_consumer.cpp:15968` |
| B02 Position tail | `sum(30+len(id)) ≤ (30+L)T` for packed records; the 30-byte footer is not an in-memory struct. | `trades`, `orders`, H | `src/source/pine_position_tail.hpp:28`, `src/source/pine_position_tail.cpp:97` |
| B03 Historical allowances | With `j=min(D,27)`: cohorts `(96+L)D+[D>0]`, ranks `(60+L)j+[j>0]`, erased `(40+L)D+(40+2L)Q+index(D+Q)`, consumed `(41+2L)Q+index(Q)+fold(Q,L)`. No current private charge for these former tables. | `orders`, `bars`, H | `scripts/arena_bound.py:188`, `scripts/arena_bound.py:195`, `docs/design/arena-bound.md:326` |
| B04 Successor roots and openings | `16R` for all issued root rows including the possible 64-row tail. Stock profile assumes zero external freezes. Outside it add `8·sum(retained handles)` and `16n` for an active sort of `n≥2` handles (`8n` otherwise), with separate rounding. | `orders`, H | `src/native_order.cpp:8668`, `src/native_order.cpp:8673`, `src/native_order.cpp:136`, `src/source/exit_scratch_versions_production.cpp:1027` |
| B05 Arena reservation | Three command shares each `C·max(1,floor(A/(16C)))`; bounded directories are reserved at open, actual claims on growth. Use the calculation below **instead of** adding a measured H. | H, `bars`, `trades`, `orders` | `src/command_scratch_production.hpp:16`, `src/command_scratch_production.cpp:122`, `src/scratch_arena.cpp:457` |
| E07 Arena metadata | For `n=floor(A/C)` chunks: `8·ceil(n/64)` bitmap payload, `slots·w(Window)`, `4·sum(cap(region.chunks))` directories, plus fixed arena and region objects. A bounded directory requests its full share; others grow geometrically and may retain space after truncation. | H with A and region capacities | `src/scratch_arena.cpp:140`, `src/scratch_arena.cpp:187`, `src/scratch_arena.cpp:348`, `src/scratch_arena.cpp:457`, `src/scratch_arena.cpp:516` |
| B06 Mapped arena | Page-floor configured cap `m` (default `32C`), `u=min(m,C)`, `slots=min(floor(m/u),n·ceil(C/u))`. At most `slots·u` mapped, possibly shorter last windows. H increments in chunks, not touched pages. | H, rss | `include/pineforge/detail/scratch_arena.hpp:124`, `src/scratch_arena.cpp:177`, `src/scratch_arena.cpp:184`, `src/scratch_arena.cpp:285` |
| B07 Command decorators | Default allowance `5·(65536 + 128·(line_bytes(512)−512) + 2048)`. Payload includes a reused prefix/read slab, tags and fixed controls. Charge actual enabled stores; mapped and bypass routes can use less. Inner backings and mutation workspaces remain separate. | H, rss | `src/command_scratch_cache.hpp:27`, `src/command_scratch_cache.cpp:30`, `src/command_scratch_production.hpp:38`, `docs/design/arena-bound.md:708` |
| B08 Shared scratch frames | `8224·floor(min(share(budget),window)/8224)` maximum frame payload **once per run**. Window is 65536 with sink, otherwise `default_spill_bytes`; `share` splits the history budget, it does not scale by series count. Charge frame directory, file descriptors' user objects and per-operation transfers separately. | H, rss, `series` | `src/engine_consumer.cpp:401`, `include/pineforge/detail/scratch_file.hpp:183`, `include/pineforge/detail/scratch_file.hpp:246`, `include/pineforge/detail/scratch_file.hpp:368`, `include/pineforge/cache_policy.hpp:289` |
| M05 Other spill extents | Per active backing sum the highest simultaneously retained offsets of journals, ledger text/indexes, order pools, script values, history, feeds and report staging. A region already in H is not an independent file. Retirements, snapshot overlap, allocator layout and backing selection determine the peak; these extra stores need their own population proofs. | H, rss, `growth`, `orders`, `trades` | `include/pineforge/detail/scratch_file.hpp:251`, `src/native_order.cpp:2363`, `include/pineforge/trade_ledger.hpp:375`, `src/matrix.cpp:76` |

Here `C=1048576`. `index(0)=0`, `index(1..32)=1024`, otherwise
`24·nextPowerOfTwo(2k)` for `index(k)` including the overlapping rehash.
`fold(0,L)=0`; for `Q>0` use
`136Q+2088(Q−1)+2096·(1+min(Q−1,9·(2L+2)))` for leaves, branches and saved
path (`docs/design/arena-bound.md:326`, `scripts/arena_bound.py:201`).
Let `B` sum E06 and B02–B04 under the stock assumptions. Including the
fourteen rounding regions gives `b=ceil(B/C)+14`, `q=max(1,floor((b−3)/13))`
and minimum `A=(b+3q)C`. Recheck `n−3·max(1,floor(n/16)) ≥ b` for a different
arena size. This does not prove a live command population fits a share.
The observed storage replacement for this estimate is
`H=max_p(C·claimed_chunks(p))`; neither `H` nor `A` is private heap.

### Host, requests and trading

Let `U,Bk,Cv,X,G` be current lots, orders, covers, attached exits and
working legs; `Y` is submitted/replaced definitions and `Z` journal events.
Take their high waters over the actual run, including unfilled work. For
example, an order on every bar with no fill has `T=0` but can grow `Y`
with `S`. Here `V(x)=w(element)·cap(x)`; nested storage is additional.

| Term | Bytes and lifetime | Inputs | Evidence |
| --- | --- | --- | --- |
| M06 Fixed instance | One derived host including inline scheduler, broker scalars, ring descriptors and optional checkpoint storage, plus allocated consumer, run, account, adapter, scratch control blocks, maps for settings and run identity. Use target layout or fit per-build base plus generated fields. Do not add inline fields twice. | rss, `state`, `indicators`, `checkpoints` | `pineforge_codegen/codegen/base.py` (`_generate_cpp`); `pineforge_codegen/codegen/emit_top.py` (`_pf_script_state_checkpoint_`); `include/pineforge/engine.hpp:1204`, `src/source/order_link_run.hpp:45`, `src/engine_consumer.cpp:363` |
| M07 Bar driver | Current input/bucket, partial script, boundary and path state; a borrowed view of the lower segment (no per-bar pointer copy) plus `V(samples)` prices for the current piece, session/selected cursors, for history ticks the current coverage row and a fixed window of the others. Max segment length and schedule matter more than `S` alone. | `bars`, `flags`, `feeds`, rss | `src/native_execution_consumer.cpp:10923`, `src/native_execution_consumer.cpp:11005`, `src/native_execution_consumer.cpp:13118`, `src/source/pine_scheduler_native.cpp:482`, `src/source/pine_scheduler_native.cpp:835` |
| M08 Static sites | `V(security_eval_states_)` plus source state per configured site: aggregator, labels, clocks, partial values, at most three projection rows, deferred auxiliaries, lower input bars (`48·capacity`), caller frames/ranges, subscriptions and feed calendar copies. Charge peak deferred/child rows per site; nested requests can overlap. | `feeds`, `bars`, rss | `include/pineforge/engine.hpp:1902`, `include/pineforge/source/pine_strategy_host.hpp:378`, `include/pineforge/source/pine_strategy_host.hpp:404`, `include/pineforge/source/pine_strategy_host.hpp:442`, `src/source/pine_strategy_host.cpp:2250`, `src/source/pine_strategy_host.cpp:3388`, `src/native_execution_consumer.cpp:11916` |
| E08 Label directory | `56·sum(site label rows)` logical, `56·cap(directory.rows)` resident row payload per shared directory. Each row includes two offsets and a bar. Slices for different sites can duplicate the same feed prices. | `feeds`, `bars` | `src/engine_aux_security.cpp:160`, `src/engine_aux_security.cpp:200`, `src/engine_aux_security.cpp:473` |
| M09 Runtime contexts | Per distinct `(template, arguments, enclosing handle)` add one entry, key string, evaluator, cursor, aggregator and the cloned members from `feeds[].members` using the script ledger below. Add active creation/replay frames and identity tracking. A late request can replay earlier input; the number of keys is data dependent. | `feeds`, `loops`, rss | `src/runtime_context.cpp:33`, `src/runtime_context.cpp:183`, `src/runtime_context.cpp:520`; `pineforge_codegen/codegen/security.py` (`_emit_runtime_security_templates`, `_emit_runtime_security_evaluator`) |
| E09 Runtime history | Batch lease borrows `N` bars, zero history copies. `64·48` bytes of bar slots per active read window in the source layout plus two counters (compiler may elide unused stack). Live-stream resident array/spool is a different route. | `feeds`, `bars` | `src/runtime_context.cpp:146`, `src/runtime_context.cpp:284`, `src/runtime_context.cpp:455`, `src/runtime_context.cpp:564`, `src/native_execution_consumer.cpp:13284` |
| M10 Machine and host books | `V(lots)+V(orders)+V(cover)+sum V(lot.exits)+V(pyramid_entries_)+V(entry_lots)`, open fees, excursion records, pending definitions, strings/notes, groups and projected lots. Include secondary queue turns and claims when materialized, live/dormant request metadata, activation and drain seeds. Sizes depend on simultaneous `U,Bk,Cv,X,G,Y`, payloads and replacements. | `orders`, `trades`, rss | `include/pineforge/order_machine.hpp:1170`, `include/pineforge/order_machine.hpp:1500`, `include/pineforge/engine.hpp:1131`, `src/source/order_link_run.hpp:105`, `src/native_order.cpp:3964`, `src/native_execution_consumer.cpp:7044`, `src/engine_report.cpp:2690` |
| M11 ID storage | Unique name text `sum len(id) ≤ D·L`, `D` saved text descriptors, nodes/routes, places starting at 16 with a three-quarter load rule, visits and pending splits. The machine remembers a subset of the component universe; repeated request, trade and comment text is additional. Measure distinct names, total bytes, collision and split state. | `orders`, `bars`, rss, H | `src/order_machine.cpp:732`, `include/pineforge/order_machine.hpp:1478`, `include/pineforge/order_machine.hpp:1516`, `include/pineforge/order_machine.hpp:1535` |
| B09 Pool prefixes | For each distinct pool charge `held ≤ limit`; excess ordered rows, names, legs, spent tickets, matches, the opening index, settlement cuts and pending children go to backing. Link splits its note budget, shares order and settlement budgets. Do not charge a full pool per table or add the logical parts of M10–M11 again. | `orders`, `trades`, H | `include/pineforge/order_machine.hpp:71`, `include/pineforge/order_machine.hpp:102`, `src/source/order_link_run.hpp:64`, `src/source/order_link_run.hpp:322`, `src/source/order_link_run.hpp:354`, `include/pineforge/cache_policy.hpp:315`, `include/pineforge/cache_policy.hpp:371` |
| M12 Order workspaces | High water of candidate queues, ranked lots, trigger sets, active trails, selected handles, cuts, arms, fills, child groups, staging survivors/quantities, FIFO reorder slices and before-images. Use `sum V(work)+owned payload` per overlapping round; fan-out depends on lots taken and legs installed. | `orders`, `trades`, rss | `src/order_machine.cpp:2292`, `src/order_machine.cpp:2962`, `src/order_machine.cpp:3271`, `src/order_machine.cpp:3549`, `src/source/order_link.cpp:714`, `src/source/order_link_book.cpp:528`, `src/source/order_link_book.cpp:708` |
| B10 Journal slots | Unbound cache limit `l=32·clamp(floor(event_bytes/w(Chunk)),1,64)` events, `w(Chunk)=32·w(optional<CommandEvent>)`. Charge chunk slots for retained range including leading slack and incoming batch, one spare, pointer capacity and four decoded vectors. On spill add `5·(32768+8)` transfer bytes and a 16-row page-log tail. The bound codec bypasses this room-making path. | `orders`, `bars`, H | `src/native_order.cpp:2236`, `src/native_order.cpp:2327`, `src/native_order.cpp:2349`, `src/native_order.cpp:2362`, `src/native_order.cpp:2617`, `src/native_order.cpp:2861` |
| M13 Event payloads | Add nested definitions, strings and vectors for decoded and incoming events; journal backing `sum(payload+8·transfers)` and page index, receipt/chain tails, notifications, command and account windows, closed-prefix folds, warnings and diagnostics. No full driver log on Window. An explicit Full policy additionally retains driver points and events with reserve hints and spills. `Z` and oversized events are not bounded by `T`. | `orders`, `bars`, `trades`, H, rss | `src/native_order.cpp:2338`, `src/native_order.cpp:2578`, `src/native_execution_consumer.cpp:4911`, `src/native_execution_consumer.cpp:9643`, `src/native_execution_consumer.cpp:9885`, `src/native_execution_consumer.cpp:13096`, `src/native_execution_consumer.cpp:15048` |
| E10 Ledger records | `216·Tretained` logical numeric/extent records per ledger, `64·216` resident record slots per such ring. Include the terminal ledger when present. Stored text, indexes, rewind versions and cache are separate. Only admitted retirement reduces the retained history. | `trades`, `flags`, H | `include/pineforge/trade_ledger.hpp:49`, `src/engine_orders.cpp:343`, `src/engine_orders.cpp:2201`, `src/engine_orders.cpp:2360`, `src/engine_report.cpp:2614` |
| B11 Ledger cache | For `r` decoded slots, `r·(216+2·w(size_t)+128)+ceil(r/256)·w(pointer)`; optional default hot-cache budget 64 MiB, explicit row policy takes precedence. Separate 64 KiB materialized allowance and 64 KiB each for fill-bar and opening pages. Cold write-only caches can allocate nothing. | `trades`, rss | `include/pineforge/trade_ledger.hpp:60`, `include/pineforge/trade_ledger.hpp:70`, `include/pineforge/cache_policy.hpp:39`, `include/pineforge/cache_policy.hpp:308`, `src/engine_orders.cpp:2198` |
| M14 Trade text and rewinds | Sum all live encoded ID, comment and other text extents, staged and replacement records, index bytes, outstanding borrowed views and temporary decodes. A long value can exceed inline cache text; measure appended bytes and the retained-history high water including rollback. | `orders`, `trades`, H, rss | `include/pineforge/trade_ledger.hpp:214`, `include/pineforge/trade_ledger.hpp:340`, `include/pineforge/trade_ledger.hpp:384`, `src/engine_orders.cpp:2221` |

For the defaults in `include/pineforge/cache_policy.hpp:27`, write
`f(x)=8224·(p+ceil(p/4))`, `p=ceil(x/8192)`. Order, match and link order
budgets are `f(13892·6144)`, `f(13892·12288)` and `f(13892·2048)`.
Many other native windows default to 64 KiB; use the particular field,
including the separate event, diagnostic, subscription, feed, site, delivery,
caller, snapshot, FX and intent windows (`include/pineforge/cache_policy.hpp:348`,
`include/pineforge/cache_policy.hpp:374`). These are bounds for their named
storage, not eager allocations or bounds on owning API copies. In B10 use
the implementation's spill loop and the size of incoming transactions, not a
universal 128-event floor or a fixture's historical byte plateau.

### Strategy state and calculation workspace

`python3 scripts/scan_generated_resources.py generated.cpp` emits one JSON
object. `counts` has a count for each list below. `line` is one-based in
that file, `body` labels the enclosing method (null for a member), `depth`
counts enclosing loops. `extent` is the requested dimension expression list;
`capacity` is its literal product, or null for a dynamic or unspecified size.
An initial length, a reserve request and the eventual capacity are different
quantities. Match later growth sites by receiver and scope. Constructor
arguments for indicators are preserved as lists: a parameter may be a
multiplier or a flag rather than a length. No expression is executed.

| Scanner lists | Emitter evidence and interpretation |
| --- | --- |
| `series`, `history_writes` | Scalar, built-in, cloned and requested histories, explicit braces or default construction; push vs update is a branch, not two writes. `pineforge_codegen/codegen/base.py` (`_generate_cpp`: `_security_ohlc_hist_series_cpp`, `cell.capacity`, `_s_{field_name}`, `Series<{cpp_type}>`); `pineforge_codegen/codegen/emit_top.py` (`_emit_on_bar`). |
| `arrays`, `maps`, `matrices`, `histories` | Vector or slice, nullable array value, map, numeric or typed matrix, arrays of lower bars including one per tuple component, local and cached collection versions. `pineforge_codegen/codegen/types.py` (`_type_spec_to_cpp`); `pineforge_codegen/codegen/array_slice.py` (`lower_storage`); `pineforge_codegen/codegen/base.py` (`is_lower_tf_array`, `_emit_local_array_history_members`); `pineforge_codegen/codegen/collection_history.py` (`_PFLocalArrayHistory`, `_collection_history_capacity`). |
| `growth` | Constructors, checked array lambda arguments and brace element counts; append, front/index/range insert, reserve, resize, journal push/concat, put/put_all, helper try_emplace, add_row/add_col, reshape and common result-producing operations. `pineforge_codegen/codegen/visit_call.py` (`_visit_func_call`: `_pf_array_new_size`, `_type_spec_to_cpp`, `PineMatrix::new_`); `pineforge_codegen/codegen/tables.py` (`_checked_array_insert`, `ARRAY_METHODS["push"]`, `journal_array_method`, `MAP_METHODS["put"]`, `_matrix_add_row`); `pineforge_codegen/codegen/security.py` (`_SECURITY_HELPER_SERIES_REF`). |
| `feeds` | Group registration alternatives by numeric site ID; keep timeframes, argument lists and runtime template members. A branch can select chart or foreign input; a template may produce many keys. `pineforge_codegen/codegen/tables.py` (`RUNTIME_REGISTER_SECURITY_EVAL_FN`); `pineforge_codegen/codegen/emit_top.py` (`RUNTIME_REGISTER_SECURITY_LOWER_TF_EVAL_FN`, `_emit_foreign_security_registration`); `pineforge_codegen/codegen/security.py` (`_emit_runtime_security_templates`). |
| `indicators`, `indicator_calls`, `precalc` | One declaration per surviving state object, including specialized wrappers and per-site variants. Constructor seeds and later resets can differ. Split calls by receiver, compute/recompute and body, including the optional cache pass. `pineforge_codegen/codegen/ta.py` (`_ta_member_name`, `_ta_one_sample_per_bar_cpp`); `pineforge_codegen/codegen/base.py` (`_ta_member_cpp_type`); `pineforge_codegen/codegen/emit_top.py` (`_emit_constructor`, `_emit_precalculate_and_run`); `pineforge_codegen/codegen/security.py` (`_emit_security_prologue_ta`). |
| `state`, `checkpoints` | Remaining direct fields, latches, strings, clocks, drawing and object arenas, journal roots; separately count rollback fields, not another execution of each declaration. `pineforge_codegen/codegen/base.py` (`_retained_alias_plan`, `_pf_lines_`); `pineforge_codegen/codegen/emit_top.py` (`_emit_script_state_hooks`). |
| `loops`, `orders` | Counted headers retain initialization, comparison, step and any refreshed end; `bindings` gives nearby scalar initializers referenced by the header. Range iterables and while conditions are recorded verbatim. Order arguments describe issuance sites. `pineforge_codegen/codegen/visit_stmt.py` (`_emit_plain_for_header`, `_for_test_and_advance`, `_emit_counter_bound_loop`, `_visit_for_in`, `_visit_while`); `src/source/order_link_run.hpp:279`. |

For `strategy_exit_with_leg_comments`, `orders[].args` keeps the optional
maker as one argument. When the generated lambda returns four texts,
`orders[].alert_texts` lists the expressions for the whole exit, limit,
fixed stop and trail, in that order. Count the exit call under T08 even
when it finds no target. Charge the maker's work under T15 only once per
call in the trading window with a matching open lot or waiting entry and
a nonempty `oca_name`. Only then are the texts built and checked for UTF-8.
Their temporary storage belongs to M15. The order keeps a check number
for each leg's effective text, not the strings.

`body_tokens` is a lexical size proxy per method, including the tokens
inside an alert maker even when it never runs. `flags` records emitted
constructor switches and the streamable-history hint before run overrides
(`pineforge_codegen/codegen/emit_top.py`: `calc_on_order_fills`,
`src_series_active`, `set_trade_history_streamable`). The scanner considers the
generated class or a standalone fragment and skips comments, literal contents,
outside support code, and checked settings loops. It is not a C++ compiler:
it keeps only the first branch of each nested `#if`, `#ifdef` or `#ifndef` group without evaluating macros. It cannot infer aliases through lambdas,
expand a helper's call graph, infer implicit allocations or prove loop trips.
Treat unmatched receivers, alternate branches and unknown expressions as
work to resolve from the run, not zero. Only charge a helper at its actual
invocation frequency. `counts` is exact for recognized textual sites.

| Term | Bytes and lifetime | Inputs | Evidence |
| --- | --- | --- | --- |
| E11 Ring extent | For each started fixed-record ring `h·w(T)` logical slots in bytes. `h` is the constructor argument (default 500). Live samples ≤ `min(h, advances)`; update replaces a slot. Add nine implicit source rings of doubles when activated, plus any helper rings instantiated by key. | `series`, `flags`, `growth`, `history_writes` | `include/pineforge/series.hpp:928`, `include/pineforge/series.hpp:1345`, `include/pineforge/source/pine_language_state.hpp:23`, `src/source/pine_scheduler_native.cpp:607` |
| B12 Ring pages | Fixed records use `k=min(1024,floor(8192/w(T)))`. A ring with `h≤k` lies in one block from its first write, as does each saved copy: 16 bytes of head and `h·w(T)` (`FlatBlock::bytes`). A longer one has at most `ceil(h/k)` logical pages per version, last page short. For unspilled pages charge directory `cap(pages)·w(shared_ptr<Page>)` and `sum(w(T)·page_size)` once per allocated image. Slots restrict the initial directory for large windows. On spill use backing, shared frames and per-access transfer up to `k·w(T)`. | `series`, `histories`, `bars`, H | `include/pineforge/series.hpp:133`, `include/pineforge/series.hpp:277`, `include/pineforge/series.hpp:354`, `include/pineforge/series.hpp:421`, `include/pineforge/series.hpp:563`, `include/pineforge/series.hpp:572` |
| M15 Non-numeric values | Text capacity plus terminators where independently allocated, encoded records and refs, graph nodes/edges, pins and user-defined values. Include current strings, helper-map keys, buckets and nodes and the text of temporary expressions. Count distinct live owners, not every handle. Widths depend on codecs, values and aliasing. | `state`, `series`, `maps`, rss | `include/pineforge/series.hpp:221`, `include/pineforge/series.hpp:400`, `include/pineforge/series.hpp:1087`; `pineforge_codegen/codegen/base.py` (`_generate_cpp`: `helper_map`) |
| M16 Arrays | For ordinary vectors `sum cap(a)·w(element)` plus nested payloads (packed bool depends on implementation). Size evolves by initial count, pushes, inserts and concatenated lengths minus removals, replacements and clears. High water includes capacity retained after clear, reallocation overlap and transient copies. Count distinct slice owners; lower arrays grow by actual children for a chart bar. | `arrays`, `growth`, `loops`, `feeds`, rss | `pineforge_codegen/codegen/tables.py` (`ARRAY_METHODS["concat"]`); `pineforge_codegen/codegen/array_slice.py` (`_PFSliceArray::window`); `pineforge_codegen/codegen/security.py` (`_emit_security_evaluator_body`: `push_back({value})`, `push_back({expr_cpp})`) |
| E12 Map geometry | Per allocated store `64 + a·roundUp8(40+w(KeyRep)+w(ValueRep))` entry bytes plus `8·buckets` when indexed. `a` grows in 4096-pair steps clipped to the configured maximum; buckets double until `a ≤ floor(b/2)+floor(b/4)`. Free slots can be reused. Count one eight-slot hot read cache per storage. Not every put adds a key. | `maps`, `growth` | `include/pineforge/map.hpp:206`, `include/pineforge/map.hpp:385`, `include/pineforge/map.hpp:615`, `include/pineforge/map.hpp:642`, `include/pineforge/map.hpp:1200`, `include/pineforge/map.hpp:1482` |
| M17 Map payloads | Encoded key/value objects, external store pages, shared identities, transaction undo, index rebuild overlap, snapshots and enumeration arrays. Use actual distinct keys over time and payload bytes. `new_()` uses the installed policy: 50,000 pairs in a converted script unless its caller sets another limit, none in a native host. | `maps`, `growth`, rss, H | `include/pineforge/map.hpp:614`, `include/pineforge/map.hpp:670`, `include/pineforge/map.hpp:769`, `include/pineforge/map.hpp:1062`, `include/pineforge/map.hpp:1489` |
| E13 Matrix payload | `8·rows·columns` for each numeric image, dense or logical scratch. One row adds `columns` cells and one column adds `rows`; ordinary handle copies share the image. `copy()` and detached snapshots have their own storage. | `matrices`, `growth` | `include/pineforge/matrix.hpp:28`, `src/matrix.cpp:69`, `src/matrix.cpp:283`, `src/matrix.cpp:356`, `src/matrix.cpp:372` |
| M18 Typed matrices and operations | Typed slots or encoded spans and blobs for `rows·columns` values, row/column exports, replacement matrices, dense borrow/materialization and operation-specific linear algebra workspace. Default policy has 100000 cells and a shared 64 MiB resident budget for participating allocations. Pinned workspaces and plain generated vectors cannot be capped by that number. | `matrices`, `growth`, rss, H | `include/pineforge/generic_matrix.hpp:206`, `include/pineforge/generic_matrix.hpp:237`, `include/pineforge/cache_policy.hpp:48`, `src/matrix.cpp:216`, `src/matrix.cpp:232`, `src/matrix.cpp:632` |
| M19 Versions and objects | `h` collection slots (default 500) plus distinct frozen contents reachable across slots; worst case every slot has a full array/matrix. Add drawing directories, records, label text, linefills, user-defined arenas, records and undo for touched objects. Version sharing, lifetimes and collector decisions depend on the script. | `histories`, `state`, `growth`, rss | `pineforge_codegen/collection_history.py` (`_PFCollectionHistory`); `pineforge_codegen/codegen/history_sharing.py` (`CACHED_COLLECTION_HISTORY_CPP`); `pineforge_codegen/codegen/base.py` (`_udt_defs`, `_generate_cpp`); `include/pineforge/drawing.hpp:1141`, `include/pineforge/drawing.hpp:2005` |
| M20 Checkpoint | Add private copies of mutable member payloads, changed shared pages, version or journal tokens and undo, previous image plus constructing temporary, and source-ring directories/changed pages. Exclude precalculation caches and fields omitted by the emitter. Measure dirtied pages and peak overlap, not one copy per historical fill. | `flags`, `checkpoints`, `history_writes`, rss | `pineforge_codegen/codegen/emit_top.py` (`_collect_script_state_members`, `_emit_script_state_hooks` for `_pf_script_state_checkpoint_` storage and restore); `src/source/pine_scheduler_native.cpp:115`, `src/source/pine_strategy_host.cpp:4619` |
| E14 Static indicator results | `sum(npc·w(result))` logical result elements in bytes, with packed bool treated separately. `npc` is the chart suffix given to `precalculate`, zero when ineligible; spare capacity may survive a fallback clear. Use each vector's element type, not universally double. | `precalc`, `bars`, `flags` | `src/source/pine_scheduler_native.cpp:363`, `src/source/pine_scheduler_native.cpp:550`, `src/source/pine_strategy_host.cpp:2152`; `pineforge_codegen/codegen/emit_top.py` (`_emit_precalculate_and_run`: `resize`, `clear`) |
| B13 Fixed-length indicator history | Per applicable object, use the window rules below, accounting for repeated instances and clones. `TaSlots` selects a flat vector or paged store; a flat checkpoint copies elements. Counts bound logical elements, not allocator bytes. | `indicators`, `indicator_calls`, `feeds` | `include/pineforge/detail/ta_sample_storage.hpp:80`, `include/pineforge/detail/ta_sample_storage.hpp:201`, `include/pineforge/detail/memseries_b.hpp:9` |
| M21 Other indicator state | Sum actual capacities of each dynamic history, validity/bar index ring, sorted/ranked export, running or saved windows, tuple results and temporary work arrays. Nested indicators add their components. A live length can require retaining earlier samples beyond the current length. Measure the executed lengths, valid samples and high waters per class. A place of `math.random` keeps its first seed inline and the others in a table of 16-byte slots: 8 of them at first, later at most 8/3 for each seed. | `indicators`, `indicator_calls`, rss, H | `include/pineforge/ta.hpp:90`, `include/pineforge/ta.hpp:1541`, `include/pineforge/ta.hpp:1768`, `include/pineforge/math.hpp:69`, `include/pineforge/source/pine_ta_length.hpp:799`, `include/pineforge/source/pine_ta_series_stats.hpp:424` |

For B13, count the inline object in M06. A cross has four doubles and
the exponential recursion has inline state (`include/pineforge/ta.hpp:511`,
`include/pineforge/ta.hpp:560`, `include/pineforge/source/pine_ta_length.hpp:148`).
For positive fixed length `l`, the compensated sum's window doubles from `min(8,l)`
up to `l` doubles (`KahanWindowSum::ensure_room` at `src/ta_moving_averages.cpp:57`). Charge
one such window for a simple average, rolling sum or RMA seed, two for RSI
and one for ATR (`include/pineforge/ta.hpp:543`, `include/pineforge/math.hpp:15`,
`include/pineforge/ta.hpp:464`, `include/pineforge/ta.hpp:491`,
`include/pineforge/ta.hpp:687`, `include/pineforge/source/pine_ta_length.hpp:1512`).
Change caps growth at `1+max(configured, requested)` for the call
(`src/ta_oscillators.cpp:174`); use the maximum over calls. Percent rank and
positional lag retain up to `l+1` samples, with slots growing from 8 by
doubling to cover the largest occupancy (`src/ta_misc.cpp:158`,
`include/pineforge/source/pine_ta_length.hpp:851`). Zero invocations may leave
all these external allocations absent.

The six supplied translations give these **hand observations**. Numbers are
declarations, not measured calls. Sample labels here refer only to
the supplied generated translation units; no sample is needed by the tool.

| Sample | Direct series | Indicator objects / cache vectors | Other evidence |
| --- | ---: | ---: | --- |
| `s1-generated.cpp` | 5 | 1 / 0 | Two registered sites, one keyed history store, requested and chart histories. |
| `s2-generated.cpp` | 1 | 5 / 3 | A growing vector with conditional front removal and a cache loop bounded by `n`. |
| `s3-generated.cpp` | 0 | 4 / 3 | One map, three put sites through temporary receivers. |
| `s4-generated.cpp` | 1 | 3 / 3 | One vector and a range loop bounded by its live size. |
| `s5-generated.cpp` | 2 | 5 / 2 | Two explicit 500-slot histories, constructor seeds and two cache resizes. |
| `s6-generated.cpp` | 0 | 4 / 2 | Two independent average sites and two cross sites. |

### Report, stream and finalization

Use `nT=T+O`, `nE=E`, `nO,nV,nK,nX,nH` for output rows, events,
constant records, traces and hashes. Set disabled categories to zero.
`s,c` are series and constant slots, `nt` distinct trace names. Obtain
optional counts from the run configuration and actual call populations,
including loops and extra calculations. A per-bar envelope for any category
is `S·max_per_bar + fixed` only with a proved maximum.

| Term | Bytes and lifetime | Inputs | Evidence |
| --- | --- | --- | --- |
| E15 Array curve and hashes | `24·cap(curve)` for the in-memory form of E06 and `24E` for its FULL export. Enabled hash vector `8·cap(hashes)` and `8nH` for the owning report copy if retained. Sink or summary can suppress owning sequences. | `bars`, rss | `include/pineforge/engine.hpp:1276`, `src/engine_report.cpp:2456`, `src/engine_report.cpp:936`, `src/engine_report.cpp` |
| E16 ABI rows | Per nonempty output `w(Header)+count·w(row)`; ordinary FULL counts `nT` trades, `nX` trace entries, `nt` borrowed-name pointers, and one diagnostic per static state. Trade rows are 112 bytes on the illustrated 64-bit layout. Over the row threshold a staging batch of `max(1,floor(budget/w(row)))` rows is released before mapping the whole output. | `trades`, `feeds`, rss | `scripts/run_strategy.py:894`, `src/engine_report.cpp:673`, `src/engine_report.cpp:993`, `src/engine_report.cpp:1017`, `src/report_trade_rows.hpp:30`, `src/report_trade_rows.hpp:104` |
| M22 Optional histories | Engine trace buffer, interned name index and text offsets, output row values and open/close times (`(8s+16)nO` logical), ordinals, constants and written flags (`9c` logical), event descriptors and messages. Measure retained rows, slots and text; streaming can retire them. | `body_tokens`, `bars`, rss, H | `include/pineforge/engine.hpp:2029`, `include/pineforge/engine.hpp:3397`, `src/engine_report.cpp:468`, `src/engine_report.cpp:528`, `src/engine_report.cpp:1281`, `src/engine_report.cpp:1371` |
| E17 Sink buffers | Per writer `1048576 + 65536 + 4095` bytes of line and aligned I/O arrays plus fixed counters and digest state. Each active curve writer/reader/batch adds `24·floor(65536/24)` bytes, with one held equity point where enabled. Count simultaneous instances, not one per row. | `bars`, H | `src/report_sink_writer.cpp:29`, `src/report_sink_writer.cpp:233`, `src/report_scratch.hpp:20`, `src/report_scratch.cpp:162`, `src/report_scratch.cpp:283`, `include/pineforge/engine.hpp:3788`, `src/native_execution_consumer.cpp:16509` |
| B14 Result stream | Successful wire bytes ≤ `U` below, including header, trailer, LF and escapes. This is a separate spool, not the writer's heap or the arena. Unknown record counts make the bound unknown. | `bars`, `trades`, `orders`, `loops` | `src/report_sink_writer.cpp:21`, `src/report_sink_writer.cpp:126`, `src/report_sink_writer.cpp:377`, `src/report_sink_writer.cpp:462`, `docs/design/arena-bound.md:658` |
| B15 Metric work | Fixed all/long/short trade accumulators, first and second return folds and snapshots. Where the separate packed return route runs, each active stream stages 8192 doubles, plus its return backing and month replay state. Do not infer another full equity array from a second pass. | `trades`, `bars`, H | `src/engine_report.cpp:734`, `src/engine_metrics.cpp:228`, `src/engine_metrics.cpp:298`, `src/engine_metrics.cpp:705`, `include/pineforge/metrics_fold.hpp:441`, `include/pineforge/metrics_fold.hpp:572` |
| E18 Totals and CSV staging | With totals support `16nT` file bytes. With disk views add `32*ceil(K/256)` index bytes (for each block of 256 trades an offset and the ends of three versions) plus the sum of formatted CSV pair lengths, each pair in three versions; the three final CSVs also have a header each. Count these once in backing. | `trades` | `scripts/run_strategy.py:2465`, `scripts/run_strategy.py:3644`, `scripts/run_strategy.py:3673`, `scripts/run_strategy.py:4741` |
| M23 Python array result | `nT` dictionaries and boxed fields, decoded ID/comment strings, `nX` trace dicts, name list, `nH+E` Python integers and list slots. They overlap native arrays until free. Add optional final book dicts, filtered references, and `K` numbered tuples for reverse output. | `trades`, `bars`, `orders`, rss | `scripts/run_strategy.py:3198`, `scripts/run_strategy.py:3698`, `scripts/run_strategy.py:3791`, `scripts/run_strategy.py:4063`, `scripts/run_strategy.py:4103`, `scripts/run_strategy.py:4808` |
| M24 Python sink result | Receipt verification, decoder and read windows, one live record per iterator, encoded line, trace-name temporary file, the records and CSV text of one block of at most 256 trades, and JSON buffers. A filter removing terminal rows can materialize `K` trade dictionaries even for a sink. Measure maximum line, simultaneous iterators and export options. | `trades`, `bars`, rss | `scripts/run_strategy.py:2484`, `scripts/run_strategy.py:2557`, `scripts/run_strategy.py:2569`, `scripts/run_strategy.py:6352`, `scripts/run_strategy.py:6577`, `docker/run_json.py:6437`, `docker/run_json.py:6474` |
| M25 Resident residual | Allocator rounding, spare vector slots not already counted, arena/heap fragmentation, stale freed blocks, page sharing and faulting, file mapping residency, transient calls, stack growth and high-water timing. Fit the difference on aligned runs; reservations and OS page cache outside the process need separate observations. | rss, H | `src/report_trade_rows.hpp:111`, `src/scratch_arena.cpp:239`, `scripts/run_strategy.py:3791`, `docs/design/arena-bound.md:683` |

For B14 define `line(x)=min(x,1048576)`. Let `a,m,t` be maximum comment,
message and trace-name bytes. Charge the full line ceiling for any unknown
width, and `nK≤1`:

```text
U = 2·1048576 + 154nE + nT·line(675+12L+6a)
    + nO·line(60+65s) + nV·line(239+6m) + nK·line(6+65c)
    + nX·line(110+6t) + 25nH
```

## Time ledger

Use wall seconds, one measured coefficient `c` per exclusive operation and
route. E/B/M below classify **work counts**; even an exact count needs a
measured cost. Let `p` range over actual price visits, `j` over sites or
contexts, `i` over generated operations. For each chart bar `b`, let `Pb`
be the path prints that reach the source walk and `Ib` the intervening
crossings. A typical single piece visits open, the two turns and close.
For lower bars sum the pieces, distinct chart boundaries and fallbacks.
Keep native sample counts separate from source price visits. A silent piece
can still update the account. Define:

```text
visits  = sum_b Pb                      crossings = sum_b Ib
Cb      = sum over points of [closing OR every_point OR (after_fills AND traded)]
calls   = sum_b Cb minus suppressed publications
eval_j  = complete_j + partial_j        (include any replay of a partial)
hits_i  = sum over invocations of its body of actual visits to site i
seconds = setup + input + walk + requests + calculations + settlement + finish
        = sum_rows sum_operations c(operation, route) · count(operation)
```

`traded` records a non-refused fill since the prior calculation. Charge a
point only once even if two predicates hold. Crossings can settle before a
point, and an after-close order need not cause another calculation on that
bar (`src/order_run.cpp:14`, `src/order_run.cpp:21`, `src/order_run.cpp:197`).
The chart delivery can skip bars before the origin or suppress the tail
(`src/source/pine_scheduler_native.cpp:983`, `src/source/pine_scheduler_native.cpp:1088`).
Price work is not proportional to `trades` alone.

| Term and class | Exclusive work count or scaling variable | Inputs | Evidence |
| --- | --- | --- | --- |
| T01 M Setup | Once per process for imports/load/ABI binding, once per attempt for settings, creation, receipt parsing, path resolution, run scopes and destruction. Charge bytes of optional provenance and planning files and actual input/override counts. | sec, `state`, `body_tokens` | `scripts/run_strategy.py:2768`, `scripts/run_strategy.py:3481`, `scripts/run_strategy.py:3842`, `src/engine_consumer.cpp:363` |
| T02 E Read and pack | One pass over each file by the reader in the strategy library: parse `N0+sum Fi_raw` rows, hash the bytes of an auxiliary file and all parsed bar records, pack `N+sum Fi` selected rows, plus any explicit timestamp-only passes. Without that reader one more pass over the bytes counts the rows first. Count a fallback reparse separately. | sec, `bars`, `feeds` | `scripts/run_strategy.py:3981`, `scripts/run_strategy.py:4000`, `scripts/run_strategy.py:4047`, `scripts/run_strategy.py:4067`, `scripts/run_strategy.py:4984` |
| T03 M Install and plan | Setters validate and copy per physical row/column, calendar and timeframe checks, auxiliary chart ranges, labeling by matching feed/site, period projections and chart count prepass. Fit per route using `N`, `sum Fi·(1+ci)` and `sum_j Fmatched(j)`; duplicate requests can repeat work. | sec, `bars`, `feeds` | `scripts/run_strategy.py:3075`, `src/source/pine_aux_security.cpp:197`, `src/engine_aux_security.cpp:401`, `src/native_execution_consumer.cpp:4643`, `src/source/pine_scheduler_native.cpp:503` |
| T04 E Pump | Visit `N` inputs and any chart-only inserts, checking boundaries and abort, consuming eligible inputs, advancing the aggregate and sealing script bars. `S` completed script dispatches include a run tail if executed. Count selected omissions explicitly. | sec, `bars` | `src/native_execution_consumer.cpp:11439`, `src/native_execution_consumer.cpp:12716`, `src/native_execution_consumer.cpp:13126`, `src/native_execution_consumer.cpp:13156`, `src/native_execution_consumer.cpp:13179` |
| T05 B Magnifier | For an ordered stored lower feed each lookup is logarithmic in `Fi` plus rows visited, with up to two extra linear turn searches per segment. Add `sum(samples per piece)` sample visits. Supplied segment providers need their own measured lookup cost. | sec, `feeds`, `bars` | `src/native_execution_consumer.cpp:10915`, `src/native_execution_consumer.cpp:10931`, `src/native_execution_consumer.cpp:10999`, `src/native_execution_consumer.cpp:11019` |
| T06 E Source walk | One pass per chart piece, `visits` print transitions and `crossings` interior deliveries. Distinguish quiet band, jump, opening, reply, immediate and optional closing rounds. Count only traversal here; matching is T07. | sec, `bars`, `flags`, `feeds` | `src/source/order_link.cpp:392`, `src/source/order_link.cpp:440`, `src/source/order_link.cpp:471`, `src/order_run.cpp:49`, `src/order_run.cpp:197` |
| T07 M Matching | Per crossing search, arming, trail or collection pass, sum visited orders, lots, exits and working legs, up to a full `Bk+U+X+G` scan per pass. Add actual candidate ordering, retries and requeues. Empty books return early; a moving price can create more rounds. | sec, `orders`, `bars`, `trades` | `src/order_machine.cpp:3100`, `src/order_machine.cpp:3257`, `src/order_machine.cpp:3331`, `src/order_machine.cpp:3538`, `src/order_machine.cpp:3604` |
| T08 M Commands | `sum hits_i` by entry, order, exit, close and cancellation. Add ID hashing/comparison bytes, group splits, ticket lookups, old-order displacement, target lots, covers, generated children and journal appends. Include never-filled placements. | sec, `orders`, `loops` | `pineforge_codegen/codegen/visit_call.py` (`_visit_strategy_call`: `strategy_entry`, `strategy_exit_with_leg_comments`); `src/source/order_link_calls.cpp:234`, `src/source/order_link_calls.cpp:334`, `src/order_machine.cpp:732`, `src/order_machine.cpp:2192` |
| T09 M Accounting | Per observed price and affected lot, mark P/L, extremes, rate, risk and maintenance; charge outstanding calls, forced cuts, waiting quantity and balance recalculations when taken. | sec, `bars`, `trades`, `orders` | `src/source/order_link.cpp:424`, `src/source/order_link.cpp:600`, `src/source/order_link.cpp:635`, `src/order_machine.cpp:1276`, `src/order_machine.cpp:1310` |
| T10 M Static requests | Per routed site count input deliveries, boundary publications, auxiliary children, native completions and foreign cursor advances. Charge lookup probes and hole searches, plus `eval_j` evaluator dispatches; count generated expression work below. `S·J` misses finer children and partial evaluations. | sec, `feeds`, `bars` | `src/source/pine_scheduler_native.cpp:636`, `src/source/pine_strategy_host.cpp:4596`, `src/source/pine_security_eval.cpp:1133`, `src/source/pine_security_eval.cpp:2123`, `src/engine_aux_security.cpp:204`, `src/native_execution_consumer.cpp:12439` |
| T11 B Runtime replay | At most current entry count key comparisons per linear lookup, plus enclosing/creation checks. For each batch context the successful consumed deltas telescope to its last frontier ≤ `N`. Sum across distinct keys; add optional storage observations per event. Compare variable-length argument bytes separately. | sec, `feeds`, `loops`, `bars` | `src/runtime_context.cpp:476`, `src/runtime_context.cpp:520`, `src/runtime_context.cpp:552`, `src/runtime_context.cpp:550`; `pineforge_codegen/codegen/security.py` (`_emit_runtime_security_evaluator`: `service.advance`) |
| T12 E Publication | `calls` chart invocations, with per-bar setup on the first calculation, session updates, series publication and broker notification. History mode publishes the reached piece; fill mode can reuse the complete bar. | sec, `bars`, `flags` | `src/source/pine_scheduler_native.cpp:852`, `src/source/pine_scheduler_native.cpp:889`, `working` at `src/source/pine_scheduler_native.cpp:1053-1056`, `src/source/pine_scheduler_native.cpp:1123` |
| T13 M Rollback | Count snapshots, restores, commits and journal actions, times bytes actually copied, detached or replayed. Fill mode restores before calculation and again after a nonclosing point. Requests can bracket a separate restore/snapshot. | sec, `checkpoints`, `flags`, `history_writes` | `src/source/pine_scheduler_native.cpp:797`, `src/source/pine_scheduler_native.cpp:1073`, `src/source/pine_scheduler_native.cpp:1103`, `src/source/pine_scheduler_native.cpp:1190`, `src/source/pine_strategy_host.cpp:4632` |
| T14 E Precalculation | For a successful enabled cache pass, `npc` iterations and `npc·count(precalc)` result writes, plus reset and source-ring updates. Count a partial failed pass only to its actual stopping point. Indicator arithmetic belongs in T16. | sec, `precalc`, `bars`, `history_writes` | `src/source/pine_strategy_host.cpp:2152`; `pineforge_codegen/codegen/emit_top.py` (`_emit_precalculate_and_run`: `resize`, `_src_series_active_`, `compute`) |
| T15 M Generated bodies | Charge scalar, conditional, helper, input-latch, string, time and history access work per actual call, separating chart, request and setup methods. `body_tokens` is a predictor, not instructions. Charge ring pushes/updates and detached page copies by site and touched bytes. | sec, `body_tokens`, `history_writes`, `feeds` | `pineforge_codegen/codegen/emit_top.py` (`_emit_on_bar`, `_emit_func_def_body`); `pineforge_codegen/codegen/security.py` (`_emit_security_evaluator_body`); `include/pineforge/series.hpp:678` |
| T16 M Indicators | Sum `hits_i·c(class, operation, length, warmup)` by call path. A cache lookup replaces online computation on the selected branch. A cross or running sum normally updates scalar state; rank visits `l` predecessors when full; dynamic windows, order statistics, growth and saved state have separate costs. | sec, `indicators`, `indicator_calls`, `precalc` | `pineforge_codegen/codegen/visit_call.py` (`_visit_func_call`: `history_advances_new_bar`); `src/ta_moving_averages.cpp:67`, `src/ta_misc.cpp:80`, `include/pineforge/ta.hpp:1768` |
| T17 M Loops | Sum initializations, tests, steps, watchdog checks and refreshed bounds across actual iterations. For an invariant inclusive integer range with positive step and valid operands, at most `1+floor(abs(end−start)/step)` body visits. Range loops visit the traversed elements; while, break, floating and refreshed ends require runtime trips. Multiply nested constant bounds; for data-dependent nests sum inner trips per outer iteration. | sec, `loops`, `arrays`, `trades` | `pineforge_codegen/codegen/visit_stmt.py` (`_start_loop_watchdog`, `_emit_plain_for_header`, `_for_test_and_advance`, `_visit_for_in`, `_visit_while`) |
| T18 M Collections | Charge moved, copied, sorted or frozen elements; shifting a vector moves its remaining suffix. Add key bytes, chain probes and rebuilds, matrix cells read/written, arithmetic dimensions and dense workspace conversion, object mutations and collection. Count loop body work here or T15/T16, not again in T17. | sec, `growth`, `maps`, `matrices`, `histories` | `pineforge_codegen/codegen/tables.py` (`ARRAY_METHODS["unshift"]`); `pineforge_codegen/collection_history.py` (`_PFCollectionHistory::close`); `include/pineforge/map.hpp:1212`, `src/matrix.cpp:356`, `src/matrix.cpp:632`, `src/matrix.cpp:1386` |
| T19 M Fill settlement | Sum applied/refused deliveries, affected lots selected per fill, surviving lots staged, commission and margin updates, child arms, partial quantities and grouped FIFO slices. Distinguish `fills` from `sum(cuts)=T`. | sec, `trades`, `orders` | `src/source/order_link.cpp:621`, `src/source/order_link.cpp:672`, `src/source/order_link_book.cpp:528`, `src/source/order_link_book.cpp:708` |
| T20 E Closed and terminal rows | One final record per cut, `T` closed rows plus `O` open-at-end presentations on success. Add actual modifications, rewinds, seals and text bytes separately; a history-reading loop can read the whole prefix many times. | sec, `trades`, `loops`, `flags` | `src/source/order_link.cpp:734`, `src/engine_orders.cpp:2194`, `src/engine_orders.cpp:2349`, `src/source/pine_strategy_host.cpp:4748`, `src/engine_report.cpp:658` |
| T21 M Recording | `E` marks, trace/output/event visits, `nH` hashes times state and text traversed, prefix witnesses and selected capture. Disabled optional histories have no row cost. | sec, `bars`, `trades`, `orders` | `src/source/pine_scheduler_native.cpp:1229`, `src/source/pine_strategy_host.cpp:5297`, `src/engine_report.cpp:528`, `src/engine_report.cpp:1281`, `src/engine_report.cpp:1371` |
| T22 M Backing traffic | Charge first touches, page misses, chunk claims, faulted bytes, spill transfers, seals, evictions, reloads, random reads and final flushes. `H` estimates simultaneous storage, not total traffic; the same region can turn over repeatedly. | sec, H, `series`, `growth`, `trades` | `src/scratch_arena.cpp:275`, `src/native_order.cpp:2576`, `include/pineforge/series.hpp:1047`, `src/report_scratch.cpp:119` |
| T23 M Report and metrics | Per ledger pass fold trades by side, per curve pass visit `E` points, including any second variance or month pass. Add ABI row conversions, tail presentation, copying, or sink formatting, hashing and writes by actual tag counts and bytes. | sec, `bars`, `trades` | `src/engine_report.cpp:598`, `src/engine_report.cpp:734`, `src/engine_report.cpp:977`, `include/pineforge/metrics_fold.hpp:572`, `src/report_sink_writer.cpp:538` |
| T24 M Consumer and export | Array conversion `nT+nX+nH+E`, per-row metadata access and text decoding, or verify then scan actual stream bytes for each view traversal. Include filter scans, optional trace-name searches, `K` numbered pairs and one reverse seek for each 256 of them, JSON/provenance bytes and teardown. | sec, `bars`, `trades` | `scripts/run_strategy.py:3672`, `scripts/run_strategy.py:3698`, `scripts/run_strategy.py:2561`, `docker/run_json.py:6451`, `scripts/run_strategy.py:4749`, `scripts/run_strategy.py:6577` |

For example, an unconditional rank inside a loop of `k` iterations in a
request evaluator has `k·eval_j` visits, not `k·S` by default. A growing
vector traversed once after each append can visit `S(S+1)/2` elements
even with just one textual loop. A capped rolling vector instead contributes
`sum_b min(b,cap)` visits. In either case a cached indicator may do its
arithmetic in a different body.

## Calibration and tracing an overrun

Join the scanner row and measurement on the exact generated file and run
configuration. Record host/ABI, parser, cold vs reused worker, report and
arena mode, enabled outputs, clipping, actual feed sizes and timeframe plan.
Check that `bars` and `trades` have the populations defined above. Preserve
failed, skipped and missing records. If either side is absent, empty, from
a different build or covers a different interval, report **NOT COMPARED**
with the offending input and both values. No measurement here certifies the
private bound described in `docs/design/arena-bound.md:683`.

1. **Choose the clock.** `scripts/run_strategy.py:3704` through
   `scripts/run_strategy.py:3713` times `run_backtest_full`, including native
   report construction, excluding Python preparation and decoding. For that
   clock drop the outside portions of T01–T03 and T24. For end-to-end
   `run_seconds` include them. Fit exclusive rates on
   comparable runs, using variation in `bars`, `trades`, feed fan-out,
   emitted sites, callback counts, window lengths and actual loop trips.
   Do not fit independent coefficients to collinear samples.
2. **Compare storage first.** Compare `arena_high_water` to the simultaneous
   claims behind B02–B05 and M05 for that profile. For excess, examine
   supplied chunks, actual open regions, per-store extents, text lengths,
   issued roots, command bursts and extra spilling users. Check rounding
   and rehash overlap. Do not subtract H from `peak_rss_bytes`.
3. **Locate the RSS peak.** Predict each phase using the payload rows and
   observed residency; compare `peak_rss_bytes` to the largest phase sum.
   Calibrate M01–M04 and M06 on the same runtime, then separate feed copies
   and site state (M07–M09), orders and trades (M10–M14), generated state
   (M15–M21), export (M22–M24) and allocator/page residual (M25). A jump
   proportional to `N0` suggests parsing; a slope in `S` with `precalc`
   suggests result vectors; a jump only with `trades` and FULL suggests
   overlapping reports. Inspect scanner `line`, `body`, `extent` and
   `growth` against the corresponding live capacities before attributing it.
4. **Localize time residuals.** Compare `run_seconds` against the sum of
   T01–T24 for that interval. Partition excess by source calculations,
   complete/partial requests, samples, rounds, row passes and I/O bytes.
   The report mirrors counts for feeds, evaluations and magnification
   (`scripts/run_strategy.py:992`, `src/engine_report.cpp:1001`); actual
   callback count is incremented at `src/source/pine_scheduler_native.cpp:855`.
   Use phase or counter observations when totals cannot distinguish terms.
   Report the remaining residual and missing counters. A rate estimate or a
   historical RSS intercept is not a source bound or an AS measurement.
