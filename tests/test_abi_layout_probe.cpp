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
struct AfterScratch { friend auto access(AfterScratch); };
struct HostAdapter { friend auto access(HostAdapter); };
struct EngineContexts { friend auto access(EngineContexts); };
template struct Access<RetiredScratch, &Adapter::retired_row_scratch_>;
template struct Access<BeforeScratch, &Adapter::pine_view_>;
template struct Access<AfterScratch, &Adapter::staged_scopes_>;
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
// The ABI pins apply to Linux x86_64 builds that use GNU libstdc++.
// PlacementTable members added in #756 grow both enclosing layouts by 32 bytes.
// The fill-time peak of the drawdown rule (one double) grows both by 8 bytes.
// The long-tick margin state of a full-margin long (four adapter members) added in #812 grows both layouts by 32 bytes.
// The eight exact-id cohort handle cache entries and replacement cursor add
// 328 bytes. Linux x86_64 GNU Debug compiler diagnostics on the PR head
// measured Adapter=90720 and Host=109624; these pins are x86_64-only.
// The request caller bindings (#871) and the per-site historical security
// projection (#694) grow PineStrategyHost by 176 bytes: Linux x86_64 GNU Release
// and Debug compiler diagnostics on the combined head measured Host=109800,
// with Adapter unchanged at 90720.
// The bar-open excursion note of the long-tick lot (one adapter member of
// five 8-byte fields, appended after the cohort handle cache, so no member
// offset moves) adds 40 bytes to both. expectation corrected: Adapter
// 90720 -> 90760 and Host 109800 -> 109840, because that member was added.
static_assert(sizeof(Scratch) == 672, "RetiredRowScratch size changed");
// expectation corrected: 90760 -> 90808, because the merged adapter members grew the measured layout.
// expectation corrected: 90808 -> 90864, because the history-tick execution state of #1223 adds 56 bytes to PineExecutionAdapter.
// expectation corrected: 90864 -> 90880, because two PyramidEntry fields add 16 bytes.
// expectation corrected: 90880 -> 90864, measured on the member box (Linux x86_64 GNU Release); #1382 drops two int64 day-ledger members.
// expectation corrected: 90864 -> 90808, because the order model changes PineExecutionAdapter's members (the separate gains and losses and the owed follow-up units go, the position projection and the per-leg session flag come), measured on the build box (Linux x86_64 GNU Release).
// expectation corrected: 90808 -> 90752, because the margin and close changes after the order model remove adapter members, measured on the build box (Linux x86_64 GNU Release).
// expectation corrected: 90752 -> 90744, because the order fixes for the closing print and the entry cap change adapter members, measured on the build box (Linux x86_64 GNU Release).
static_assert(sizeof(Adapter) == 90744, "PineExecutionAdapter size changed");
#ifndef PINEFORGE_RUNTIME_LAYOUT_MEASURE_ONLY
// Linux x86_64 GNU libstdc++ compiler diagnostics agree in Release and Debug
// on the integrated tree. Measurement mode skips this pin and is never a
// passing ABI gate.
// expectation corrected: 109840 -> 109936, because SymInfo's price tick table (#1189, 48 bytes) grows both the engine base and the adapter it holds.
// expectation corrected: 109936 -> 110024, because the history-tick execution state of #1223 grows PineStrategyHost by 88 bytes, the adapter's 56 included.
// expectation corrected: 110024 -> 110048, because the second auxiliary feed (#1339) adds a shared_ptr (16 bytes) and a flag (1 byte and 7 of padding) to PineStrategyHost; computed from the member layout, to be confirmed by the first compile.
// expectation corrected: 110048 -> 110160, because the parsed session calendar of #1391 (the scheduled last-slot check of islastbar_regular) adds 112 bytes to PineStrategyHost; it is declared after the adapter, so no pinned offset moves.
// expectation corrected: 110160 -> 110176, because the scheduler gains the chart origin and
// prefix members, #1421.
// expectation corrected: 110176 -> 110312, because PyramidEntry fields reflow the host.
// #1533 adds an engine member: +24 B, measured on the Linux x86_64 libstdc++ build.
// expectation corrected: 110336 -> 110320, measured on the member box (Linux x86_64 GNU Release); #1382 drops two int64 day-ledger members.
// expectation corrected: 110320 -> 110264, because the same adapter members change PineStrategyHost, measured on the build box (Linux x86_64 GNU Release).
// expectation corrected: 110264 -> 110208, because the same adapter members change PineStrategyHost, measured on the build box (Linux x86_64 GNU Release).
// expectation corrected: 110208 -> 110200, because the same adapter members change PineStrategyHost, measured on the build box (Linux x86_64 GNU Release).
// expectation corrected: 110200 -> 110216, because the order changes since that pin grow PineStrategyHost by 16 bytes, measured by the compiler on the build box (Linux x86_64 GNU Release).
static_assert(sizeof(Host) == 110216,
              "PineStrategyHost size changed; measure and pin the final layout");
#endif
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
static_assert(PF_STREAM_ENGINE_LAYOUT_VERSION == 22u,
              "the order model's consumer layout requires layout stamp 22");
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
    print_offset("RetiredRowScratch::working_roots", scratch, &Scratch::working_roots);
    if constexpr (HasRosterRoots<Scratch>::value)
        print_offset("RetiredRowScratch::roster_roots", scratch, &Scratch::roster_roots);
    print_offset("RetiredRowScratch::lot_openings", scratch, &Scratch::lot_openings);
    print_offset("RetiredRowScratch::successor_lots", scratch, &Scratch::successor_lots);
    print_offset("RetiredRowScratch::released_origins", scratch, &Scratch::released_origins);
    print_offset("RetiredRowScratch::lot_probe", scratch, &Scratch::lot_probe);
    print_offset("RetiredRowScratch::roster_pass_due", scratch, &Scratch::roster_pass_due);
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
    print_offset("PineExecutionAdapter::staged_scopes_", adapter, access(AfterScratch{}));
    std::printf("abi sizeof PineStrategyHost=%zu\n", sizeof(Host));
    print_offset("PineStrategyHost::adapter_", host, access(HostAdapter{}));
    pineforge::BacktestEngine& engine = storage;
    std::printf("abi sizeof BacktestEngine=%zu\n", sizeof(pineforge::BacktestEngine));
    print_offset("BacktestEngine::runtime_contexts_", engine, access(EngineContexts{}));
#if defined(__linux__) && defined(__x86_64__) && defined(__GLIBCXX__)
    bool pins_hold = true;
    pins_hold &= pin("sizeof RetiredRowScratch", sizeof(Scratch), 672);
    // expectation corrected: 90864 -> 90880, because two PyramidEntry fields add 16 bytes.
    // expectation corrected: 90880 -> 90864, measured on the member box (Linux x86_64 GNU Release); #1382 drops two int64 day-ledger members.
    // expectation corrected: 90864 -> 90808, because the order model changes PineExecutionAdapter's members, measured on the build box (Linux x86_64 GNU Release).
    // expectation corrected: 90808 -> 90752, because the margin and close changes after the order model remove adapter members, measured on the build box (Linux x86_64 GNU Release).
    // expectation corrected: 90752 -> 90744, because the order fixes for the closing print and the entry cap change adapter members, measured on the build box (Linux x86_64 GNU Release).
    pins_hold &= pin("sizeof PineExecutionAdapter", sizeof(Adapter), 90744);
#ifndef PINEFORGE_RUNTIME_LAYOUT_MEASURE_ONLY
    // expectation corrected: 110176 -> 110312, because PyramidEntry fields reflow the host.
    // #1533 adds an engine member: +24 B, measured on the Linux x86_64 libstdc++ build.
    // expectation corrected: 110336 -> 110320, measured on the member box (Linux x86_64 GNU Release); #1382 drops two int64 day-ledger members.
    // expectation corrected: 110320 -> 110264, because the same adapter members change PineStrategyHost, measured on the build box (Linux x86_64 GNU Release).
    // expectation corrected: 110264 -> 110208, because the same adapter members change PineStrategyHost, measured on the build box (Linux x86_64 GNU Release).
    // expectation corrected: 110208 -> 110200, because the same adapter members change PineStrategyHost, measured on the build box (Linux x86_64 GNU Release).
    // expectation corrected: 110200 -> 110216, because the order changes since that pin grow PineStrategyHost by 16 bytes, measured by the compiler on the build box (Linux x86_64 GNU Release).
    pins_hold &= pin("sizeof PineStrategyHost", sizeof(Host), 110216);
#else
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
        pins_hold &= pin("sizeof PlacementSnapshot", sizeof(Snap), 2056);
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
    pins_hold &= pin("RetiredRowScratch::working_roots",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::working_roots), 448);
    pins_hold &= pin("RetiredRowScratch::lot_openings",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::lot_openings), 472);
    pins_hold &= pin("RetiredRowScratch::successor_lots",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::successor_lots), 496);
    pins_hold &= pin("RetiredRowScratch::released_origins",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::released_origins), 520);
    pins_hold &= pin("RetiredRowScratch::lot_probe",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::lot_probe), 544);
    pins_hold &= pin("RetiredRowScratch::roster_pass_due",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::roster_pass_due), 568);
    pins_hold &= pin("RetiredRowScratch::live_families",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::live_families), 576);
    pins_hold &= pin("RetiredRowScratch::origin_fronts_pinned",
                     member_offset(adapter.*access(RetiredScratch{}), &Scratch::origin_fronts_pinned), 664);
    // expectation corrected: pine_view_ 89112 -> 89160, retired_row_scratch_ 89120 -> 89168, staged_scopes_ 89792 -> 89840
    // and adapter_ 6440 -> 6488 (+48 each), because SymInfo's price tick table (#1189, 48 bytes) sits ahead of them.
    // expectation corrected: pine_view_ 89160 -> 89216, retired_row_scratch_ 89168 -> 89224, staged_scopes_ 89840 -> 89896
    // (+56 each), because #1223's history-tick state grows the adapter ahead of them; adapter_ stays at 6488.
    // #1533 then moves adapter_ to 6512 (+24 B, below).
    // expectation corrected: pine_view_ 89216 -> 89200, retired_row_scratch_ 89224 -> 89208, staged_scopes_ 89896 -> 89880
    // (-16 each, with sizeof 90880 -> 90864), measured on the Linux x86_64 libstdc++ build.
    // expectation corrected: pine_view_ 89200 -> 89144, retired_row_scratch_ 89208 -> 89152, staged_scopes_ 89880 -> 89824
    // (-56 each, with sizeof 90864 -> 90808), because the order model changes the adapter members ahead of them,
    // measured on the build box (Linux x86_64 GNU Release).
    pins_hold &= pin("PineExecutionAdapter::pine_view_",
                     member_offset(adapter, access(BeforeScratch{})), 89144);
    pins_hold &= pin("PineExecutionAdapter::retired_row_scratch_",
                     member_offset(adapter, access(RetiredScratch{})), 89152);
    pins_hold &= pin("PineExecutionAdapter::staged_scopes_",
                     member_offset(adapter, access(AfterScratch{})), 89824);
    // #1533 adds an engine member ahead of adapter_: +24 B, measured on the Linux x86_64 libstdc++ build.
    pins_hold &= pin("PineStrategyHost::adapter_",
                     member_offset(host, access(HostAdapter{})), 6512);
    return pins_hold ? 0 : 1;
#else
    std::printf("abi pins skipped: not linux x86_64 libstdc++\n");
    return 0;
#endif
}
