// Derived from rule 13 (machine play); no TradingView reading
#include <pineforge/source/pine_strategy_host.hpp>

#define PINEFORGE_TEST_ALLOCATION_BYTES
#include "global_allocation_replacement.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Adapter = source::PineExecutionAdapter;
using SourceHost = source::PineStrategyHost;

int failures = 0;
#define CHECK(condition) do {                                                  \
    if (!(condition)) {                                                        \
        ++failures;                                                            \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition);  \
    }                                                                          \
} while (false)

#ifdef PINEFORGE_HAS_TRADE_SCRATCH_V1
struct ScratchFixture {
    using Status = detail::ScratchStatus;
    static constexpr std::size_t page_size = 512;
    std::vector<std::byte> storage = std::vector<std::byte>(64u * 1024u * 1024u);
    detail::ScratchKeyOrder order = SourceHost::trade_scratch_order();
    std::uint64_t comparisons = 0, reads = 0, writes = 0, syncs = 0;
    static Status compare(void* context, const detail::ScratchByteSource& a,
                          const detail::ScratchByteSource& b, int& result) noexcept {
        auto& self = *static_cast<ScratchFixture*>(context);
        ++self.comparisons;
        return self.order.compare(self.order.context, a, b, result);
    }
    static void charge(void* context, const detail::ScratchIoCharge& io) noexcept {
        auto& self = *static_cast<ScratchFixture*>(context);
        CHECK(io.kind == detail::ScratchBackingKind::test_memory);
        if (io.operation == detail::ScratchIoOperation::read_page) ++self.reads;
        if (io.operation == detail::ScratchIoOperation::write_page) ++self.writes;
        if (io.operation == detail::ScratchIoOperation::sync) ++self.syncs;
    }
    detail::FixedMemoryScratchBacking backing{
        {storage.data(), storage.size()}, page_size, {this, charge}};
    detail::CommandScratchStore store{
        {2, page_size, 1, 1, {order.id, this, compare}, detail::ScratchOpenMode::create_empty},
        &backing};
    std::uint64_t resident = store.stats().resident_bytes;

    std::uint64_t digest() {
        std::array<std::byte, page_size> page{};
        std::uint64_t result = 0;
        CHECK(store.state_digest({page.data(), page.size()}, result) == Status::ok);
        return result;
    }
    void check_empty() {
        CHECK(store.status() == Status::ok);
        CHECK(!store.transaction_active());
        CHECK(store.record_count() == 0);
        const auto stats = store.stats();
        CHECK(stats.resident_bytes == resident);
        CHECK(resident > 0);
        static std::uint64_t fixed_resident = 0;
        if (!fixed_resident) fixed_resident = resident;
        CHECK(resident == fixed_resident);
        CHECK(stats.page_reads == reads && stats.page_writes == writes && stats.syncs == syncs);
    }
    void check_queries(std::size_t population) {
        CHECK(store.begin() == Status::ok);
        using Key = std::array<std::uint64_t, 4>;
        detail::ScratchSpanSource empty(detail::ScratchBytes{});
        const auto refused_before = global_allocation::refused;
        global_allocation::refusing = true;
        for (std::size_t index = 0; index < population; ++index) {
            const Key key{0, index * 2, 0, 0};
            detail::ScratchSpanSource source(
                {reinterpret_cast<const std::byte*>(key.data()), sizeof key});
            detail::ScratchHandle handle = detail::scratch_no_handle;
            CHECK(store.put(source, empty, handle) == Status::ok);
        }
        CHECK(store.record_count() == population);
        CHECK(store.stats().backing_pages > 2);
        std::size_t levels = 0;
        for (auto count = population; count; count >>= 1) ++levels;
        std::uint64_t maximum = 0;
        for (std::size_t index = 0; index < population; ++index) {
            const auto probe_index = (index * 73) % population;
            const Key key{0, probe_index * 2 + 1, 0, 0};
            detail::ScratchSpanSource source(
                {reinterpret_cast<const std::byte*>(key.data()), sizeof key});
            detail::ScratchHandle handle = detail::scratch_no_handle;
            const auto before = comparisons;
            const auto status = store.lower_bound(source, handle);
            CHECK(status == (probe_index + 1 == population ? Status::end : Status::ok));
            maximum = std::max(maximum, comparisons - before);
            if (status == Status::ok) {
                Key actual{};
                CHECK(store.read(handle, detail::ScratchField::key, 0,
                    {reinterpret_cast<std::byte*>(actual.data()), sizeof actual}) == Status::ok);
                CHECK((actual == Key{0, (probe_index + 1) * 2, 0, 0}));
            } else CHECK(handle == detail::scratch_no_handle);
        }
        CHECK(maximum > 0 && maximum <= 8 * (levels + 1));
        CHECK(store.rollback() == Status::ok);
        global_allocation::refusing = false;
        CHECK(global_allocation::refused == refused_before);
        check_empty();
        std::printf("X07 ordered queries=%zu max_rows_visited=%llu resident=%llu\n", population,
            static_cast<unsigned long long>(maximum), static_cast<unsigned long long>(resident));
    }
};
#endif

template<class Tag, typename Tag::type Member>
struct PrivateAccess {
    friend typename Tag::type access(Tag) { return Member; }
};
struct PublishTag {
    using type = void (SourceHost::*)(const Bar&);
    friend type access(PublishTag);
};
template struct PrivateAccess<PublishTag, &SourceHost::scheduler_record_range_end>;
struct PlacementTag {
    using type = source::PlacementTable Adapter::*;
    friend type access(PlacementTag);
};
template struct PrivateAccess<PlacementTag, &Adapter::placement_>;
struct PhasesTag {
    using type = detail::ScratchSequence<std::uint8_t> Adapter::*;
    friend type access(PhasesTag);
};
template struct PrivateAccess<PhasesTag, &Adapter::trade_exit_phase_>;
struct PhaseFinalTag {
    using type = std::size_t Adapter::*;
    friend type access(PhaseFinalTag);
};
template struct PrivateAccess<PhaseFinalTag, &Adapter::exit_phase_final_>;
struct PhaseDigestTag {
    using type = std::uint64_t Adapter::*;
    friend type access(PhaseDigestTag);
};
template struct PrivateAccess<PhaseDigestTag, &Adapter::exit_phase_digest_>;

struct Host final : SourceHost {
    std::array<Bar, 4> bars{};
    const std::size_t exits;

    // The three nearest limits belong to s2, s1 and s0, in that order.
    static std::string exit_name(std::size_t offset) {
        if (offset <= 3) return "s" + std::to_string(3 - offset);
        if (offset == 4) return "unknown";
        return "limit-" + std::to_string(offset);
    }

    explicit Host(std::size_t population = 0) : exits(population) {
        source::PineStrategyConfig config;
        // Fund the largest opening, including the two units outside the limits.
        config.initial_capital = 1000000.0;
        config.margin_long = config.margin_short = 0.0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
        for (std::size_t i = 0; i < bars.size(); ++i)
            bars[i] = {100.0, 101.0, 99.0, 100.0, 1.0, 60000 * static_cast<std::int64_t>(i + 1)};
        bars.back().high = 101.0 + exits;
        run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        CHECK(last_error().empty());
        CHECK(closed_trade_count() == (exits ? exits + 1 : 0));
        CHECK(live_position_size() == 1.0);
        CHECK(report_trade_count() == static_cast<int>(closed_trade_count() + 1));
    }
    void on_source_bar(const Bar&) override {
        constexpr double na = std::numeric_limits<double>::quiet_NaN();
        if (pine_bar_index() == 0)
            strategy_entry("L", true, na, na, exits ? exits + 2.0 : 1.0,
                           "entry payload wider than a string inline buffer");
        if (!exits) return;
        if (pine_bar_index() == 1) strategy_close("L", "first", 1.0);
        if (pine_bar_index() == 2) {
            for (std::size_t offset = exits; offset > 0; --offset) {
                strategy_exit(exit_name(offset), "L", 100.0 + offset, na, na, na, na,
                              100.0, "exit " + std::to_string(offset), 1.0);
            }
        }
    }
    Adapter& adapter() { return adapter_; }
    detail::ScratchSequence<std::uint8_t>& phases() { return adapter_.*access(PhasesTag{}); }
    std::vector<std::uint8_t> phase_values() const {
        const auto& phases = adapter_.*access(PhasesTag{});
        return std::vector<std::uint8_t>(phases.begin(), phases.end());
    }
    void publish(double price = 100.0) {
        auto terminal = bars.back();
        terminal.close = price;
        (this->*access(PublishTag{}))(terminal);
    }
    std::uint64_t adapter_hash() {
        BrokerStateHashSink sink;
        adapter_.hash_state(sink);
        return sink.h;
    }
};

// Read either version of the phase interface as an optional byte. The
// original byte reader reports a discrete print even past the last fill.
template<class A>
auto recorded(const A& adapter, std::size_t index, int)
        -> decltype(adapter.recorded_exit_phase(index)) {
    return adapter.recorded_exit_phase(index);
}
template<class A>
std::optional<std::uint8_t> recorded(const A& adapter, std::size_t index, long) {
    return adapter.exit_phase_value(index);
}

// No TradingView reading is possible: a script cannot omit a fill's phase from the ledger; the native contract follows release 1.16.0.
void missing_phase_is_not_a_discrete_print() {
    Host host;
    const auto none = static_cast<std::uint8_t>(NativePathPhase::None);
    host.phases().push_back(none);
    CHECK(recorded(host.adapter(), 0, 0) == none);
    CHECK(!recorded(host.adapter(), 1, 0).has_value());
    CHECK(!host.adapter().is_open_phase_exit(1));
    CHECK(host.phases().size() == 1);
}

std::size_t peak_bytes = 0;
void record_bytes(std::size_t) {
    peak_bytes = std::max(peak_bytes, global_allocation::live_bytes);
}

bool same_double(double a, double b) {
    return std::memcmp(&a, &b, sizeof a) == 0;
}

void same_trade(const Trade& a, const Trade& b) {
    CHECK(a.entry_time == b.entry_time && a.exit_time == b.exit_time);
    CHECK(same_double(a.entry_price, b.entry_price));
    CHECK(same_double(a.exit_price, b.exit_price));
    CHECK(same_double(a.qty, b.qty));
    CHECK(same_double(a.pnl, b.pnl));
    CHECK(same_double(a.pnl_pct, b.pnl_pct));
    CHECK(a.is_long == b.is_long);
    CHECK(a.entry_bar_index == b.entry_bar_index && a.exit_bar_index == b.exit_bar_index);
    CHECK(a.entry_id == b.entry_id && a.exit_id == b.exit_id);
    CHECK(a.entry_comment == b.entry_comment && a.exit_comment == b.exit_comment);
    CHECK(a.exit_from_bracket == b.exit_from_bracket);
    CHECK(same_double(a.max_runup, b.max_runup));
    CHECK(same_double(a.max_drawdown, b.max_drawdown));
    CHECK(same_double(a.commission, b.commission));
    CHECK(a.entry_incarnation == b.entry_incarnation);
    CHECK(a.open_at_end == b.open_at_end && a.close_cause == b.close_cause);
}

void prepare_publication(Host& host, std::size_t phase_rows, bool unchanged_phases) {
    // Warm the publication itself before the population and counting window.
    host.publish();
    auto& placement = host.adapter().*access(PlacementTag{});
    for (std::uint64_t index = 0; index < 3; ++index) {
        source::PlacementSnapshot row;
        row.source_id = "s" + std::to_string(index);
        row.from_entry = "L";
        row.command_sequence = 10 * (index + 1);
        placement.try_emplace(index + 1, std::move(row));
    }
    // Vary only the internal phase storage, never the settled rows.
    auto& phases = host.phases();
    phases.clear();
    phases.push_back(static_cast<std::uint8_t>(NativePathPhase::None));
    for (std::size_t index = 0; index < phase_rows; ++index) {
        const auto phase = unchanged_phases
            ? index == 1 ? NativePathPhase::Low : NativePathPhase::High
            : index % 5 == 0 ? NativePathPhase::Open
            : index % 5 == 1 ? NativePathPhase::High
            : index % 5 == 2 ? NativePathPhase::Low
            : index % 5 == 3 ? NativePathPhase::Close : NativePathPhase::None;
        phases.push_back(static_cast<std::uint8_t>(phase));
    }
    host.adapter().*access(PhaseFinalTag{}) = phases.size();
    auto& digest = host.adapter().*access(PhaseDigestTag{});
    digest = 1469598103934665603ULL;
    for (const auto phase : phases) digest = Adapter::fold_exit_phase(digest, phase);
}

void check_fills(const Host& actual, const Host& expected, std::size_t population) {
    if (actual.closed_trade_count() != population + 1
        || expected.closed_trade_count() != population + 1) {
        std::fprintf(stderr, "NOT COMPARED: expected %zu closes, got %zu and %zu\n",
                     population + 1, actual.closed_trade_count(), expected.closed_trade_count());
        ++failures;
        return;
    }
    // Derived from rule 10 (machine play); no TradingView reading
    // The partial close leaves one unit per limit and one to mark. The
    // last bar rises through the levels in the opposite order to the calls.
    const auto first = actual.closed_trade(0);
    CHECK(!first.exit_from_bracket && first.qty == 1.0 && first.exit_price == 100.0);
    CHECK(first.entry_time == actual.bars[1].timestamp && first.exit_time == actual.bars[2].timestamp);
    same_trade(first, expected.closed_trade(0)); // Derived from rule 15 (machine play); no TradingView reading
    for (std::size_t i = 1; i <= population; ++i) {
        const auto row = actual.closed_trade(i);
        CHECK(row.exit_from_bracket && row.entry_id == "L" && row.qty == 1.0);
        CHECK(row.entry_time == first.entry_time && row.exit_time == actual.bars[3].timestamp);
        CHECK(row.exit_id == Host::exit_name(i) && row.exit_price == 100.0 + i);
        same_trade(row, expected.closed_trade(i)); // Derived from rule 15 (machine play); no TradingView reading
    }
}

// TradingView displayed N before F, YR before XR and XT before YT.
// Each pair followed the fills. A fill at the open preceded the later one.
struct PairHost final : SourceHost {
    const char* first;
    const char* second;
    std::vector<std::string> fills;

    PairHost(const char* a, const char* b) : first(a), second(b) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
    }
    void on_source_bar(const Bar&) override {
        const auto absent = na<double>();
        if (pine_bar_index() == 0) strategy_entry("entry", true, absent, absent, 3);
        if (pine_bar_index() != 1) return;
        strategy_exit(second, "entry", 102, absent, absent, absent, absent, 100, "", 1);
        strategy_exit(first, "entry", 101, absent, absent, absent, absent, 100, "", 1);
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.closed_trade_count) fills.push_back(event.request().label);
    }
};

void reported_pair(const char* first, const char* second, double open) {
    PairHost host(first, second);
    const Bar bars[]{{100, 100, 100, 100, 1, 0}, {100, 100, 100, 100, 1, 60000},
                     {open, 103, 100, 102, 1, 120000}};
    host.run(bars, 3, "1", "1");
    if (!host.last_error().empty() || host.fills.size() != 2 || host.trade_count() != 2) {
        ++failures;
        std::fprintf(stderr, "NOT COMPARED: expected 2 fills and 2 closes, got %zu and %d: %s\n",
                     host.fills.size(), host.trade_count(), host.last_error().c_str());
        return;
    }
    CHECK(host.fills[0] == first && host.fills[1] == second);
    CHECK(host.get_report_trade(0).exit_id == first);
    CHECK(host.get_report_trade(1).exit_id == second);
}

void exercise(std::size_t population, std::size_t phase_rows, bool unchanged_phases = false) {
#ifdef PINEFORGE_HAS_TRADE_SCRATCH_V1
    ScratchFixture scratch;
    CHECK(scratch.store.status() == detail::ScratchStatus::ok);
    scratch.check_queries(population);
    const auto scratch_digest = scratch.digest();
#endif
    Host actual(population);
    Host expected(population);
#ifdef PINEFORGE_HAS_TRADE_SCRATCH_V1
    actual.set_trade_scratch(scratch.store);
#endif
    prepare_publication(actual, phase_rows, unchanged_phases);
    prepare_publication(expected, phase_rows, unchanged_phases);
    for (int publication = 0; publication < 2; ++publication) {
#ifdef PINEFORGE_HAS_TRADE_SCRATCH_V1
        const auto comparisons_before = scratch.comparisons;
        const auto writes_before = scratch.writes;
#endif
        peak_bytes = 0;
        global_allocation::live_bytes = 0;
        global_allocation::on_recorded = record_bytes;
        global_allocation::recording = true;
        const double mark = publication == 0 ? 101.0 : 99.0;
        actual.publish(mark);
        global_allocation::recording = false;
        global_allocation::on_recorded = nullptr;
#ifdef PINEFORGE_HAS_TRADE_SCRATCH_V1
        scratch.check_empty();
        CHECK(scratch.digest() == scratch_digest);
        CHECK(scratch.comparisons == comparisons_before);
        CHECK(scratch.writes == writes_before);
#endif
        if (actual.report_trade_count() != static_cast<int>(population + 2)) {
            std::fprintf(stderr, "NOT COMPARED: expected %zu report rows, got %d\n",
                         population + 2, actual.report_trade_count());
            ++failures;
            return;
        }
        CHECK(actual.get_report_trade(static_cast<int>(population + 1)).exit_price == mark);
        // Derived from rule 1 (machine play); no TradingView reading
        check_fills(actual, expected, population);
        CHECK(actual.phase_values() == expected.phase_values());
        CHECK(actual.adapter().*access(PhaseFinalTag{})
              == expected.adapter().*access(PhaseFinalTag{}));
        CHECK(actual.adapter().*access(PhaseDigestTag{})
              == expected.adapter().*access(PhaseDigestTag{}));
        CHECK(actual.adapter_hash() == expected.adapter_hash());
        constexpr std::size_t kPublicationBytes = 2048;
        CHECK(peak_bytes <= kPublicationBytes);
        std::printf("X07 population=%zu phase_rows=%zu publication=%d peak=%zu bound=%zu\n",
                    population, phase_rows, publication, peak_bytes, kPublicationBytes);
    }
}

void placement_changes_after_fills(bool exact_pair_first) {
#ifdef PINEFORGE_HAS_TRADE_SCRATCH_V1
    ScratchFixture scratch;
    CHECK(scratch.store.status() == detail::ScratchStatus::ok);
#endif
    constexpr std::size_t population = 12;
    Host actual(population);
    Host expected(population);
#ifdef PINEFORGE_HAS_TRADE_SCRATCH_V1
    actual.set_trade_scratch(scratch.store);
#endif
    prepare_publication(actual, population, false);
    prepare_publication(expected, population, false);
    auto& placement = actual.adapter().*access(PlacementTag{});
    auto& reference = expected.adapter().*access(PlacementTag{});

    const auto check_output = [&] {
        // Derived from rule 1 (machine play); no TradingView reading
        check_fills(actual, expected, population);
        CHECK(actual.phase_values() == expected.phase_values());
        CHECK(actual.adapter().*access(PhaseFinalTag{})
              == expected.adapter().*access(PhaseFinalTag{}));
        CHECK(actual.adapter().*access(PhaseDigestTag{})
              == expected.adapter().*access(PhaseDigestTag{}));
        CHECK(actual.adapter_hash() == expected.adapter_hash());
    };
    const auto check_query = [&](const std::string& id, const std::string& from,
                                 std::uint64_t answer) {
        CHECK(placement.command_sequence_for(id, from) == answer);
        CHECK(reference.command_sequence_for(id, from) == answer);
        CHECK(actual.adapter().command_sequence_for_exit(id, from) == answer);
        CHECK(expected.adapter().command_sequence_for_exit(id, from) == answer);
    };
    const auto check_republication = [&] {
        const auto before = placement.sequence_work();
        actual.publish();
        CHECK(placement.sequence_work() == before);
        check_output();
    };
    const auto append = [&](std::uint64_t incarnation, const std::string& id,
                            const std::string& from, std::uint64_t sequence) {
        source::PlacementSnapshot row;
        row.source_id = id;
        row.from_entry = from;
        row.command_sequence = sequence;
        CHECK(placement.try_emplace(incarnation, row).second);
        CHECK(reference.try_emplace(incarnation, std::move(row)).second);
    };
    const auto republish_against_oracle = [&] {
        check_republication();
        check_republication();
#ifdef PINEFORGE_HAS_TRADE_SCRATCH_V1
        scratch.check_empty();
#endif
    };

    CHECK(placement.size() == 3);
    check_republication();
    const auto absent = ~std::uint64_t{0};
    check_query("s0", "L", 10);
    check_query("s1", "L", 20);
    check_query("s2", "L", 30);
    check_query("s0", "other", 10);
    check_query("unknown", "L", absent);
    check_republication();

    const auto direct = placement.sequence_work();
    CHECK(direct[1] > 0 && direct[3] == 0);
    append(4, "unrelated", "L", 40);
    for (std::uint64_t i = 5; i <= 257; ++i)
        append(i, "extra", "L", i);
    check_query("extra", "L", 5);
    const auto indexed = placement.sequence_work();
    CHECK(indexed[2] > direct[2] && indexed[3] > direct[3] && indexed[4] > direct[4]);
    republish_against_oracle();
    check_query("s0", "L", 10);
    check_query("s1", "L", 20);
    check_query("s2", "L", 30);
    check_query("s0", "other", 10);
    check_query("unknown", "L", absent);
    check_query("unrelated", "L", 40);

    if (exact_pair_first) {
        append(258, "s2", "L", 1);
        republish_against_oracle();
        check_query("s0", "L", 10);
        check_query("s1", "L", 20);
        check_query("s2", "L", 1);
        check_query("s2", "other", 1);
        check_query("unknown", "L", absent);
        return;
    }

    append(258, "unknown", "other", 5);
    republish_against_oracle();
    check_query("unknown", "L", 5);
    check_query("unknown", "other", 5);

    append(259, "s2", "L", 1);
    republish_against_oracle();
    check_query("s0", "L", 10);
    check_query("s1", "L", 20);
    check_query("s2", "L", 1);
    check_query("s2", "other", 1);
    check_query("unknown", "L", 5);
}
}  // namespace

int main() {
    missing_phase_is_not_a_discrete_print();
    reported_pair("N", "F", 100);
    reported_pair("YR", "XR", 100);
    reported_pair("XT", "YT", 100);
    reported_pair("Open", "Later", 101);
    exercise(128, 128);
    exercise(2048, 2048);
    exercise(97, 10);
    exercise(3, 3, true);
    placement_changes_after_fills(false);
    placement_changes_after_fills(true);
    std::printf("%s X07 same-bar trade scratch (%d failures)\n",
                failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
