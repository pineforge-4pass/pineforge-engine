#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdio>
#include <memory>

namespace abi_layout_probe {
using Adapter = pineforge::source::PineExecutionAdapter;
using Host = pineforge::source::PineStrategyHost;

// Explicit member instantiation follows the adapter storage tests' access
// convention without changing the classes or their access specifiers.
template<class Tag, auto Member> struct Access {
    friend auto access(Tag) { return Member; }
};
struct HostAdapter { friend auto access(HostAdapter); };
struct EngineContexts { friend auto access(EngineContexts); };
template struct Access<HostAdapter, &Host::adapter_>;
template struct Access<EngineContexts, &pineforge::BacktestEngine::runtime_contexts_>;

class ProbeHost final : public Host {
public:
    void on_source_bar(const pineforge::Bar&) override {}
};

// The member may be declared by a base class of the object.
template<class Object, class Pointer>
std::size_t member_offset(const Object& object, Pointer member) {
    // Use actual subobject addresses so non-standard-layout hosts need no offsetof.
    const auto* base = reinterpret_cast<const unsigned char*>(std::addressof(object));
    const auto* field = reinterpret_cast<const unsigned char*>(std::addressof(object.*member));
    return static_cast<std::size_t>(field - base);
}

template<class Object, class Pointer>
void print_offset(const char* name, const Object& object, Pointer member) {
    std::printf("abi offset %s=%zu\n", name, member_offset(object, member));
}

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
// expectation corrected: 33 -> 34, because a series of up to 1,024 values lies in one block and the
// consumer stores how far a run has come on its calendar (tests/stream_engine_layout_pins.inc).
// expectation corrected: 34 -> 35, because the consumer loses the switch between two forms of a
// journal step and a list nobody filled (tests/stream_engine_layout_pins.inc).
// expectation corrected: 35 -> 36, because the strategy host is made of a handle and nine parts
// and has no class below it (tests/stream_engine_layout_pins.inc).
// expectation corrected: 36 -> 37, because the consumer keeps the rows that a joined chart reads where
// others lie outside the hours (tests/stream_engine_layout_pins.inc).
// expectation corrected: 37 -> 39 (no release has 38), because the engine also keeps whether somebody has set the session's
// kind (tests/stream_engine_layout_pins.inc).
// expectation corrected: 39 -> 40 (no release has 39), because the machine of the orders also keeps where it writes down what
// a script's calls change (tests/stream_engine_layout_pins.inc).
static_assert(PF_STREAM_ENGINE_LAYOUT_VERSION == 40u,
              "the engine and consumer layouts require layout stamp 40");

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
    std::printf("abi sizeof PineExecutionAdapter=%zu\n", sizeof(Adapter));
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
    // expectation corrected: 7624 -> 7616, because PineStrategyHost has no
    // StreamCalculationSchedule base any more, and so not its pointer.
    // expectation corrected: 7616 -> 7552, because BacktestEngine loses four
    // members nobody read, 64 B of its size.
    // expectation corrected: 7552 -> 6200, because the engine ahead of adapter_ is
    // 6176 B now: more members have left it, and it is made of nine parts.
    // expectation corrected: 6200 -> 6208, because the list of all trading days that the
    // engine keeps also says whether the run has rows from ahead of it (SessionDates).
    pins_hold &= pin("PineStrategyHost::adapter_",
                     member_offset(host, access(HostAdapter{})), 6208);
    return pins_hold ? 0 : 1;
#else
    // tests/CMakeLists.txt registers the row on Linux x86_64 only. A build for
    // anything else has no numbers to compare, and it never passes.
    std::printf("NOT COMPARED: the layout was measured on Linux x86_64 with GNU libstdc++\n");
    return 1;
#endif
}
