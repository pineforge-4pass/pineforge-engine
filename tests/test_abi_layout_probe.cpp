#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdio>
#include <memory>
#include <type_traits>
#include <utility>

namespace abi_layout_probe {
using Adapter = pineforge::source::PineExecutionAdapter;
using Host = pineforge::source::PineStrategyHost;

// Explicit member instantiation follows the adapter storage tests' access
// convention without changing the classes or their access specifiers.
template<class Tag, auto Member> struct Access {
    friend auto access(Tag) { return Member; }
};
struct RetiredScratch { friend auto access(RetiredScratch); };
struct BeforeScratch { friend auto access(BeforeScratch); };
struct HostAdapter { friend auto access(HostAdapter); };
struct EngineContexts { friend auto access(EngineContexts); };
template struct Access<RetiredScratch, &Adapter::retired_row_scratch_>;
template struct Access<BeforeScratch, &Adapter::pine_view_>;
template struct Access<HostAdapter, &Host::adapter_>;
template struct Access<EngineContexts, &pineforge::BacktestEngine::runtime_contexts_>;

class ProbeHost final : public Host {
public:
    void on_source_bar(const pineforge::Bar&) override {}
};

template<class Object, class Member>
std::size_t member_offset(const Object& object, Member Object::*member) {
    // Use actual subobject addresses so non-standard-layout hosts need no offsetof.
    const auto* base = reinterpret_cast<const unsigned char*>(std::addressof(object));
    const auto* field = reinterpret_cast<const unsigned char*>(std::addressof(object.*member));
    return static_cast<std::size_t>(field - base);
}

template<class Object, class Member>
void print_offset(const char* name, const Object& object, Member Object::*member) {
    std::printf("abi offset %s=%zu\n", name, member_offset(object, member));
}

// The same probe also reads headers that still expose the roster workspace.
template<class Scratch, class = void>
struct HasRosterRoots : std::false_type {};
template<class Scratch>
struct HasRosterRoots<Scratch, std::void_t<decltype(&Scratch::roster_roots)>>
    : std::true_type {};

using Scratch = std::remove_reference_t<
    decltype(std::declval<Adapter&>().*access(RetiredScratch{}))>;

#if defined(__linux__) && defined(__x86_64__) && defined(__GLIBCXX__)
// expectation corrected: 8 -> 9, because BacktestEngine gained one virtual
// (security_eval_ambient: a vtable slot; no member, size or offset moved).
// expectation corrected: 9 -> 11 (10 was an unmerged stamp and is retired), because
// the merged members moved the engine layout; its pins are measured for 11.
// expectation corrected: 11 -> 12, because the declarations of
// WorkingRequestCore::InstanceBinding and FixedGridLeads changed under the engine layout.
// expectation corrected: 12 -> 13, because NativeRunSpec gained
// exact_waypoint_execution (#1223) under the engine layout.
// expectation corrected: 13 -> 14, because the extreme window changes the layout of ta::Highest and ta::Lowest.
// expectation corrected: 14 -> 15, because NativeCoordinate gained distribution_point (#1262) under the engine layout.
// expectation corrected: 14 -> 15, because BacktestEngine gains the virtual set_aux_security_finer_feed (#1339).
// expectation corrected: 15 -> 16, because the merge carries both 15 raises: the virtual
// set_aux_security_finer_feed (#1339) and NativeCoordinate::distribution_point (#1262).
// expectation corrected: 16 -> 17, because ta::ExtremeRing keeps the first bar of the current run of calls (#1329).
// expectation corrected: 17 -> 18, because native_calendar::SessionDay keeps the nominal date of a masked session (#1391).
// expectation corrected: 18 -> 19, because PyramidEntry and Trade keep the sampled run-up
// and drawdown (#900).
// expectation corrected: 19 -> 20, because native_calendar::FixedGridLeads keeps the stamp
// lead the declared day roll removed (#1530).
// expectation corrected: 21 -> 22, because the order model moves NativeExecutionConsumer's size and its selected epoch by 8 bytes under the engine layout.
// expectation corrected: 22 -> 23, because the engine no longer stores a second tick.
// Stamp 24: lots and trades keep the number of closes before the entry, trades
// keep the closed balance, and the report sink keeps the totals descriptor.
// expectation corrected: 25 -> 26, because BacktestEngine gains the virtual set_host_symbol_string
// and NativeRunSpec keeps the unfilled order cap, so the consumer's state_ and every consumer
// member after it move by 8 bytes.
// expectation corrected: 26 -> 27, because the engine uses the order machine and the native
// margin notice (include/pineforge/pineforge.h:2335).
// expectation corrected: 27 -> 28, because the order machine stores lot balances.
// expectation corrected: 28 -> 29, because BacktestEngine and NativeExecutionConsumer changed size after layout 28.
// expectation corrected: 29 -> 30, because drawing copies changed the DrawingFile, DrawingLabelSource
// and DrawingSlot layouts (tests/stream_engine_layout_pins.inc).
// expectation corrected: 30 -> 31, because the run-memory stores grow BacktestEngine
// (tests/stream_engine_layout_pins.inc).
// expectation corrected: 31 -> 32, because the run virtuals take the bar magnifier switch as an int
// (tests/stream_engine_layout_pins.inc).
// expectation corrected: 32 -> 33, because SymInfo and NativeRunSpec keep a symbol's regular and
// extended hours, and the consumer the bounds on a program's lists behind one pointer
// (tests/stream_engine_layout_pins.inc).
// expectation corrected: 33 -> 34, because a series of up to 1,024 values lies in one block, the
// consumer stores how far a run has come on its calendar, and the trail price that no run set left
// BacktestEngine (tests/stream_engine_layout_pins.inc).
static_assert(PF_STREAM_ENGINE_LAYOUT_VERSION == 34u,
              "the 2.0.0 engine and consumer layouts require layout stamp 34");
static_assert(!HasRosterRoots<Scratch>::value,
              "RetiredRowScratch::roster_roots must be absent");
#endif

template<class Scratch>
void print_scratch(const Scratch& scratch) {
    std::printf("abi sizeof RetiredRowScratch=%zu\n", sizeof(Scratch));
    print_offset("RetiredRowScratch::roots", scratch, &Scratch::roots);
    print_offset("RetiredRowScratch::askable_origins", scratch, &Scratch::askable_origins);
    print_offset("RetiredRowScratch::live_groups", scratch, &Scratch::live_groups);
    print_offset("RetiredRowScratch::source_bars", scratch, &Scratch::source_bars);
    print_offset("RetiredRowScratch::candidates", scratch, &Scratch::candidates);
    print_offset("RetiredRowScratch::candidate_names", scratch, &Scratch::candidate_names);
    print_offset("RetiredRowScratch::first_reissues", scratch, &Scratch::first_reissues);
    print_offset("RetiredRowScratch::origin_pins", scratch, &Scratch::origin_pins);
    print_offset("RetiredRowScratch::doomed", scratch, &Scratch::doomed);
    print_offset("RetiredRowScratch::held", scratch, &Scratch::held);
    print_offset("RetiredRowScratch::released", scratch, &Scratch::released);
    print_offset("RetiredRowScratch::unsuperseded", scratch, &Scratch::unsuperseded);
    print_offset("RetiredRowScratch::reissue_high_water", scratch, &Scratch::reissue_high_water);
    print_offset("RetiredRowScratch::reissue_cycle", scratch, &Scratch::reissue_cycle);
    print_offset("RetiredRowScratch::reissues", scratch, &Scratch::reissues);
    print_offset("RetiredRowScratch::next_reissues", scratch, &Scratch::next_reissues);
    print_offset("RetiredRowScratch::new_candidates", scratch, &Scratch::new_candidates);
    print_offset("RetiredRowScratch::known_candidates", scratch, &Scratch::known_candidates);
    print_offset("RetiredRowScratch::unresolved_candidates", scratch, &Scratch::unresolved_candidates);
    print_offset("RetiredRowScratch::adopted_reissues", scratch, &Scratch::adopted_reissues);
    if constexpr (HasRosterRoots<Scratch>::value)
        print_offset("RetiredRowScratch::roster_roots", scratch, &Scratch::roster_roots);
    print_offset("RetiredRowScratch::live_families", scratch, &Scratch::live_families);
    print_offset("RetiredRowScratch::origin_fronts_pinned", scratch, &Scratch::origin_fronts_pinned);
}

#if defined(__linux__) && defined(__x86_64__) && defined(__GLIBCXX__)
bool pin(const char* name, std::size_t actual, std::size_t expected) {
    if (actual == expected)
        return true;
    std::printf("abi PIN FAILED %s expected=%zu actual=%zu\n", name, expected, actual);
    return false;
}
#endif
} // namespace abi_layout_probe

int main() {
    using namespace abi_layout_probe;
    ProbeHost storage;
    Host& host = storage;
    auto& adapter = host.*access(HostAdapter{});
    print_scratch(adapter.*access(RetiredScratch{}));
    std::printf("abi sizeof PineExecutionAdapter=%zu\n", sizeof(Adapter));
    print_offset("PineExecutionAdapter::pine_view_", adapter, access(BeforeScratch{}));
    print_offset("PineExecutionAdapter::retired_row_scratch_", adapter, access(RetiredScratch{}));
    std::printf("abi sizeof PineStrategyHost=%zu\n", sizeof(Host));
    print_offset("PineStrategyHost::adapter_", host, access(HostAdapter{}));
    pineforge::BacktestEngine& engine = storage;
    std::printf("abi sizeof BacktestEngine=%zu\n", sizeof(pineforge::BacktestEngine));
    print_offset("BacktestEngine::runtime_contexts_", engine, access(EngineContexts{}));
#if defined(__linux__) && defined(__x86_64__) && defined(__GLIBCXX__)
    bool pins_hold = true;
#ifdef PINEFORGE_RUNTIME_LAYOUT_MEASURE_ONLY
    // A successful measurement command is never a successful layout test.
    pins_hold = false;
#endif
    {
        // PlacementSnapshot gained pooc_old_exit_cancel_flip after projection_after_close:
        // the size is unchanged, the bools after it move by one byte.
        using Snap = pineforge::source::PlacementSnapshot;
        const Snap snap{};
        // expectation corrected: sizeof 2040 -> 2048 and projection_opposite_market_predecessor 529 -> 531, because
        // #1223's history-tick state adds sizing.placement_evaluation, history_cancel_close and history_whole_lot_close.
        // expectation corrected: 2048 -> 2056, because requested_qty_percent adds a double before these fields.
        // expectation corrected: 524/525/526/531/536 -> 532/533/534/539/544, because all five follow that double.
        // expectation corrected: 2056 -> 2048, because ABI 10 removed the
        // projection_tv_carry_qty double after market_cascade_depth (0ee64a896,
        // CHANGELOG.md:196, include/pineforge/source/pine_adapter.hpp:402).
        // Only the digest keeps its zero (src/source/pine_state_hash.cpp:309).
        pins_hold &= pin("sizeof PlacementSnapshot", sizeof(Snap), 2048);
        pins_hold &= pin("PlacementSnapshot::projection_after_close", member_offset(snap, &Snap::projection_after_close), 532);
        pins_hold &= pin("PlacementSnapshot::pooc_old_exit_cancel_flip", member_offset(snap, &Snap::pooc_old_exit_cancel_flip), 533);
        pins_hold &= pin("PlacementSnapshot::close_first_entry", member_offset(snap, &Snap::close_first_entry), 534);
        pins_hold &= pin("PlacementSnapshot::projection_opposite_market_predecessor",
                         member_offset(snap, &Snap::projection_opposite_market_predecessor), 539);
        pins_hold &= pin("PlacementSnapshot::projection_predecessor", member_offset(snap, &Snap::projection_predecessor), 544);
    }
    pins_hold &= pin("RetiredRowScratch::roots",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::roots), 0);
    pins_hold &= pin("RetiredRowScratch::askable_origins",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::askable_origins), 24);
    pins_hold &= pin("RetiredRowScratch::live_groups",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::live_groups), 48);
    pins_hold &= pin("RetiredRowScratch::source_bars",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::source_bars), 72);
    pins_hold &= pin("RetiredRowScratch::candidates",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::candidates), 96);
    pins_hold &= pin("RetiredRowScratch::candidate_names",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::candidate_names), 120);
    pins_hold &= pin("RetiredRowScratch::first_reissues",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::first_reissues), 144);
    pins_hold &= pin("RetiredRowScratch::origin_pins",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::origin_pins), 168);
    pins_hold &= pin("RetiredRowScratch::doomed",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::doomed), 192);
    pins_hold &= pin("RetiredRowScratch::held",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::held), 216);
    pins_hold &= pin("RetiredRowScratch::released",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::released), 240);
    pins_hold &= pin("RetiredRowScratch::unsuperseded",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::unsuperseded), 264);
    pins_hold &= pin("RetiredRowScratch::reissue_high_water",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::reissue_high_water), 288);
    pins_hold &= pin("RetiredRowScratch::reissue_cycle",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::reissue_cycle), 296);
    pins_hold &= pin("RetiredRowScratch::reissues",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::reissues), 304);
    pins_hold &= pin("RetiredRowScratch::next_reissues",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::next_reissues), 328);
    pins_hold &= pin("RetiredRowScratch::new_candidates",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::new_candidates), 352);
    pins_hold &= pin("RetiredRowScratch::known_candidates",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::known_candidates), 376);
    pins_hold &= pin("RetiredRowScratch::unresolved_candidates",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::unresolved_candidates), 400);
    pins_hold &= pin("RetiredRowScratch::adopted_reissues",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::adopted_reissues), 424);
    // #1533 adds an engine member ahead of adapter_: +24 B, measured on the Linux x86_64 libstdc++ build.
    // The base symbol's string and two vectors put the adapter at byte 6592.
    // Measured on the same build: BacktestEngine has no net_profit_roundoff doubles,
    // PineStrategyHost has one pointer for its StreamCalculationSchedule base, and the
    // equity fold keeps one double fewer for its bar returns.
    // The late order book and host pieces (order machine state, native order
    // link, scratch store) grow the engine ahead of adapter_ by 760 B: the
    // engine is 7336 B and the adapter starts at byte 7376 on the same build.
    // The run-memory stores grow the engine by 184 B more: the engine is 7520 B
    // and the adapter starts at byte 7560 on the same build.
    // expectation corrected: 7560 -> 7624, because SymInfo gains the texts regular_hours and
    // extended_hours, two strings of 32 B: the engine is 7584 B.
    // expectation corrected: 7624 -> 7616, because the trail price that no run set left the
    // engine, one double: the engine is 7576 B.
    pins_hold &= pin("PineStrategyHost::adapter_",
                     member_offset(host, access(HostAdapter{})), 7616);
    return pins_hold ? 0 : 1;
#else
    // tests/CMakeLists.txt registers the row on Linux x86_64 only. A build for
    // anything else has no numbers to compare, and it never passes.
    std::printf("NOT COMPARED: the layout was measured on Linux x86_64 with GNU libstdc++\n");
    return 1;
#endif
}
