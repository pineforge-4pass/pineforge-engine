// Keep the real order comparisons independent of the scratch codec tests.
#include <pineforge/detail/disk_id_table.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <pineforge/detail/disk_resident_id_table.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include "cohort_table_fixture.hpp"
#include "standalone_tree_slab.hpp"
#include "../src/source/pine_adapter.cpp"
#include "../src/source/pine_state_hash.cpp"

namespace tree_ram_fixture {
using namespace pineforge;
namespace no = pineforge::native_order;
using detail::ScratchManifest;
using detail::ScratchResource;
using detail::ScratchSlab;
constexpr double kNa = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1736121600000LL;

void require(bool value, const char* why) {
    if (!value) throw std::runtime_error(why);
}
bool same_bits(double left, double right) {
    return std::memcmp(&left, &right, sizeof left) == 0;
}
std::shared_ptr<ScratchSlab> owner(bool ram, std::uint64_t rows, std::uint64_t bytes,
                                 std::uint64_t ranks, std::uint64_t rank_bytes) {
    if (!ram) return {};
    ScratchManifest manifest;
    manifest.U = rows; manifest.B_U = bytes;
    manifest.V = ranks; manifest.B_V = rank_bytes;
    return std::make_shared<cohort_fixture::TreeSlab>(manifest);
}

std::vector<Bar> flat_tape(int n) {
    std::vector<Bar> bars;
    for (int i = 0; i < n; ++i)
        bars.push_back({100.0, 101.0, 99.0, 100.0, 1.0, kStart + i * 60000LL});
    return bars;
}
void compare_trade(const Trade& a, const Trade& b) {
    require(a.entry_time == b.entry_time && a.exit_time == b.exit_time
            && a.entry_bar_index == b.entry_bar_index && a.exit_bar_index == b.exit_bar_index
            && a.entry_id == b.entry_id && a.exit_id == b.exit_id
            && a.entry_comment == b.entry_comment && a.exit_comment == b.exit_comment
            && a.entry_incarnation == b.entry_incarnation && a.is_long == b.is_long
            && a.open_at_end == b.open_at_end && a.exit_from_bracket == b.exit_from_bracket
            && a.close_cause == b.close_cause, "disk/RAM trade identity and metadata");
    require(same_bits(a.entry_price, b.entry_price) && same_bits(a.exit_price, b.exit_price)
            && same_bits(a.qty, b.qty) && same_bits(a.pnl, b.pnl)
            && same_bits(a.pnl_pct, b.pnl_pct) && same_bits(a.commission, b.commission)
            && same_bits(a.max_runup, b.max_runup) && same_bits(a.max_drawdown, b.max_drawdown),
            "disk/RAM trade numeric bits");
}

class TreeHost : public source::PineStrategyHost {
public:
    explicit TreeHost(std::shared_ptr<ScratchSlab> slab, bool recording = true,
                      bool process_on_close = false, int pyramiding = 4)
        : slab_(std::move(slab)) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = pyramiding;
        config.process_orders_on_close = process_on_close;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = 0.5;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        set_broker_state_hash_recording(recording);
        if (slab_) {
            const auto& limits = slab_->manifest();
            pf_scratch_tables_v1 policy{};
            policy.struct_size = sizeof policy;
            policy.version = 1;
            policy.backend = PF_SCRATCH_TABLE_BOUNDED_MEMORY;
            policy.U = limits.U;
            policy.B_U = limits.B_U;
            policy.V = limits.V;
            policy.B_V = limits.B_V;
            // Reserve nonempty index regions so an unwanted bind is observable.
            policy.K_e = limits.U;
            policy.K_c = limits.U;
            require(set_scratch_tables_v1(&policy) == 0, "select bounded host scratch");
        }
    }
    void bind_trees() {
        const auto& run = scratch_tables_for_run();
        require(bool(run) == bool(slab_), slab_
                ? "NOT COMPARED: expected bounded scratch, got disk"
                : "NOT COMPARED: expected disk scratch, got bounded");
        if (run) {
            for (const auto index : {ScratchResource::erased_index, ScratchResource::consumed_index}) {
                const auto& region = run->region(index);
                require(region.capacity > 0, "NOT COMPARED: index capacity=0, expected positive");
                require(region.logical_extent == 0, "begin materialized an unused order index");
            }
        }
        cohorts_.clear();
        cohorts_.bind_scratch(slab_, ScratchResource::cohort);
        reads.clear(); source_reads.clear();
    }
    auto& cohorts() { return cohorts_; }
    void seed_cohort(const std::string& id) {
        cohorts().emplace(id, {}).first->second.handle = cohort_open();
    }
    void sample() {
        reads.push_back(broker_state_hash());
        source_reads.push_back(source_hash());
    }
    std::uint64_t source_hash() const {
        BrokerStateHashSink sink;
        adapter_.hash_state(sink);
        return sink.h;
    }
    bool pending(const char* id, const char* from) const {
        const auto& view = pending_intent_view();
        for (int i = 0; i < view.size(); ++i) {
            pf_pending_order_v1_t row{};
            require(view.copy_v1(i, &row) == 0, "copy a real pending-intent row");
            if (std::strcmp(row.id, id) == 0 && std::strcmp(row.from_entry, from) == 0) return true;
        }
        return false;
    }
    const std::vector<std::uint64_t>& recorded() const { return broker_state_hashes_; }
    const std::shared_ptr<ScratchSlab>& slab() const { return slab_; }
    std::vector<std::uint64_t> reads, source_reads;
private:
    std::shared_ptr<ScratchSlab> slab_;
    cohort_fixture::Table cohorts_;
};

void compare_runs(const TreeHost& disk, const TreeHost& ram) {
    require(disk.last_error().empty(), disk.last_error().c_str());
    require(ram.last_error().empty(), ram.last_error().c_str());
    require(disk.trade_count() > 0 && disk.trade_count() == ram.trade_count(), "real trade populations");
    for (int i = 0; i < disk.trade_count(); ++i) compare_trade(disk.get_trade(i), ram.get_trade(i));
    require(!disk.reads.empty() && disk.reads == ram.reads, "every callback broker hash");
    require(disk.source_reads == ram.source_reads && disk.source_hash() == ram.source_hash(),
            "complete adapter fold");
    require(disk.recorded() == ram.recorded() && disk.broker_state_hash() == ram.broker_state_hash(),
            "recorded and final broker folds");
}

class MultiHost final : public TreeHost {
public:
    explicit MultiHost(bool ram) : TreeHost(owner(ram, 3, 3, 3, 3), true, true) {
        // ANY lets each child close its own lot, exposing the book's order.
        fixture_configuration().close_entries_rule_any = true;
    }
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) bind_trees();
        if (i == 0) strategy_entry("A", true);
        if (i == 2) strategy_entry("Q", true);
        if (i == 4) strategy_entry("B", true);
        if (i == 6) strategy_exit("global", "", 100.5, 99.5);
        if (i == 10) strategy_entry("A", true);
        if (i == 12) strategy_entry("B", false);
        if (i == 15) strategy_close("B");
        sample();
    }
};

void multi_entry_and_global_child_order() {
    MultiHost disk(false), ram(true);
    const auto bars = flat_tape(20);
    for (int repeat = 0; repeat < 2; ++repeat) {
        disk.run(bars.data(), static_cast<int>(bars.size()));
        ram.run(bars.data(), static_cast<int>(bars.size()));
        compare_runs(disk, ram);
        // The global exit checks machine order: A and Q share a place and newer Q goes first.
        const std::vector<std::string> expected{"Q", "A", "B"};
        for (const auto* host : {&disk, &ram}) {
            std::vector<std::string> children;
            for (int i = 0; i < host->trade_count(); ++i) {
                const auto trade = host->get_trade(i);
                if (trade.exit_id == "global") children.push_back(trade.entry_id);
            }
            require(children == expected, "one global exit closes Q, A and B in order");
        }
    }
}

int triangle(int index, int period) {
    const int phase = index % (2 * period);
    return phase < period ? phase : 2 * period - phase;
}
double reversal_price(int index) {
    return 0.25 * (400 + 2 * triangle(index, 9)
                   + 3 * triangle(index, 23) - triangle(index, 4));
}
std::vector<Bar> reversal_tape() {
    std::vector<Bar> bars;
    for (int i = 0; i < 96; ++i) {
        const double open = reversal_price(i), close = reversal_price(i + 1);
        bars.push_back({open, std::max(open, close) + 0.5, std::min(open, close) - 0.5,
                        close, 1.0, kStart + i * 60000LL});
    }
    return bars;
}
class ReversalHost final : public TreeHost {
public:
    ReversalHost(bool ram, bool recording) : TreeHost(owner(ram, 5, 6, 5, 6), recording, false, 2) {}
    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i == 0) { bind_trees(); reversals = 0; last_side_ = 0; }
        const double position = live_position_size();
        if (position != 0.0) {
            const int side = position > 0.0 ? 1 : -1;
            if (last_side_ != 0 && side != last_side_) ++reversals;
            last_side_ = side;
        }
        // The exact L/S/L2/B/orders/brackets/close witness from
        // test_adapter_reversal_storage.cpp:143-185, now disk versus slab.
        if (i % 6 == 1) strategy_entry("L", true);
        if (i % 6 == 4) strategy_entry("S", false);
        if (i % 12 == 2 && position > 0.0) strategy_entry("L2", true);
        if (i % 18 == 9) strategy_entry("B", true);
        if (i % 18 == 15) strategy_entry("B", false);
        if (position > 0.0) strategy_exit("xl", "L", bar.close + 2.0, bar.close - 2.0);
        if (position < 0.0)
            strategy_exit("xs", "S", bar.close - 2.0, bar.close + 2.0,
                          kNa, kNa, kNa, 100.0, {}, 1.0);
        if (i % 10 == 7) strategy_close("L", {}, 1.0);
        if (i % 14 == 11) strategy_order("o", true, 1.0);
        if (i % 14 == 12) strategy_order("o", false, 1.0);
        sample();
    }
    std::size_t reversals = 0;
private:
    int last_side_ = 0;
};

void reversal_witness_on_the_slab() {
    const auto bars = reversal_tape();
    for (const bool magnifier : {false, true}) {
        for (const bool recording : {false, true}) {
            ReversalHost disk(false, recording), ram(true, recording);
            disk.run(bars.data(), static_cast<int>(bars.size()), "", "", magnifier, 4,
                     MagnifierDistribution::ENDPOINTS);
            ram.run(bars.data(), static_cast<int>(bars.size()), "", "", magnifier, 4,
                    MagnifierDistribution::ENDPOINTS);
            compare_runs(disk, ram);
            require(disk.reversals > 1 && disk.reversals == ram.reversals,
                    "both runs repeatedly reverse");
            require(recording ? !ram.recorded().empty() : ram.recorded().empty(),
                    "recording-on and recording-off both execute the witness");
        }
    }
}

class OrphanHost final : public TreeHost {
public:
    explicit OrphanHost(bool ram) : TreeHost(owner(ram, 3, 5, 2, 2)) {}
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) {
            bind_trees();
            // Rule 9 ignores an exit without a matching lot or working entry.
            // Give the guard a parent so it must disappear on the reversal.
            strategy_entry("L", true);
            strategy_exit("orphan-x", "L", 200.0, 0.5);
        }
        if (i == 1) {
            queued_before_flip = pending("orphan-x", "L");
            strategy_entry("S", false);
        }
        if (i == 2) {
            reversed = live_position_size() < 0.0;
            removed_after_flip = !pending("orphan-x", "L");
        }
        sample();
    }
    bool queued_before_flip = false;
    bool reversed = false, removed_after_flip = false;
};

void reversal_cancels_the_old_lots_exit() {
    OrphanHost disk(false), ram(true);
    const auto bars = flat_tape(5);
    disk.run(bars.data(), static_cast<int>(bars.size()));
    ram.run(bars.data(), static_cast<int>(bars.size()));
    compare_runs(disk, ram);
    require(disk.queued_before_flip && ram.queued_before_flip,
            "the long has a working exit before the reversal");
    require(disk.reversed && ram.reversed && disk.removed_after_flip && ram.removed_after_flip,
            "the reversal cancels the long's exit");
}

std::string rank_id(int ordinal) {
    // The last id uses the full 64 bytes admitted by this profile.
    if (ordinal == 27) return std::string(64, 'Z');
    return std::string(1, static_cast<char>('A' + ordinal));
}
class CutoffHost final : public TreeHost {
public:
    // The 28 ids use 27 + 64 bytes. All must reach the trade report.
    explicit CutoffHost(bool ram) : TreeHost(owner(ram, 28, 91, 27, 27), true, true, 32) {}
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) bind_trees();
        if (i < 28) strategy_entry(rank_id(i), true);
        if (i == 28) strategy_close_all();
        sample();
    }
};

void all_twenty_eight_ids_close_once() {
    CutoffHost disk(false), ram(true);
    const auto bars = flat_tape(32);
    disk.run(bars.data(), static_cast<int>(bars.size()));
    ram.run(bars.data(), static_cast<int>(bars.size()));
    compare_runs(disk, ram);
    require(ram.trade_count() == 28, "all 28 entries open and close");
    for (const auto* host : {&disk, &ram}) {
        std::vector<std::string> closed;
        for (int i = 0; i < host->trade_count(); ++i)
            closed.push_back(host->get_trade(i).entry_id);
        for (int i = 0; i < 28; ++i)
            require(std::count(closed.begin(), closed.end(), rank_id(i)) == 1,
                    "close-all covers every entry once, including the 64-byte id");
    }
}

struct TreeSnapshot {
    std::array<std::uint64_t, detail::kScratchRegionCount> extents{};
    std::array<std::vector<std::uint8_t>, detail::kScratchRegionCount> bytes;
    bool operator==(const TreeSnapshot& other) const {
        return extents == other.extents && bytes == other.bytes;
    }
};
TreeSnapshot snapshot(const ScratchSlab& slab) {
    TreeSnapshot result;
    for (std::size_t i = 0; i < result.bytes.size(); ++i) {
        const auto& region = slab.regions()[i];
        result.extents[i] = region.logical_extent;
        result.bytes[i].resize(static_cast<std::size_t>(region.logical_extent));
        slab.read_at(region, 0, result.bytes[i].data(), result.bytes[i].size());
    }
    return result;
}
template<class F> void capacity_failure(const char* resource, F operation) {
    bool caught = false;
    try { operation(); }
    catch (const detail::ScratchCapacityError& error) {
        caught = true;
        const auto failure = classify_run_failure(error);
        require(failure.code == RunFailureCode::scratch_capacity_exceeded && failure.args
                && *failure.args == std::string("{\"resource\":\"") + resource + "\"}",
                "adapter capacity carries its closed tree resource");
    }
    require(caught, "adapter operation must refuse before changing state");
}

class CohortRefusalHost final : public TreeHost {
public:
    CohortRefusalHost() : TreeHost(owner(true, 1, 1, 1, 1)) {}
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        bind_trees();
        strategy_order("A", true, 1.0);
        seed_cohort("A");
        const auto broker_before = broker_state_hash();
        const auto source_before = source_hash();
        const auto bytes_before = snapshot(*slab());
        const auto requests_before = pending_order_count();
        capacity_failure("cohort_ids_total", [&] { cohorts().require_insert("B"); });
        require(broker_state_hash() == broker_before && source_hash() == source_before
                && snapshot(*slab()) == bytes_before
                && pending_order_count() == requests_before,
                "accepted-opening capacity fails before commands, origins and source publication");
        // A already owns handle 1. A refused B must not consume handle 2.
        require(cohort_open().value == 2, "cohort overflow consumes no kernel cohort handle");
        checked = true;
    }
    bool checked = false;
};

// One-row byte/row ticket witnesses, not witnesses of the 4,096 resident cap.
class ReversalCohortTicketHost final : public TreeHost {
public:
    ReversalCohortTicketHost() : TreeHost(owner(true, 1, 1, 1, 1), true, false, 2) {}
    void on_source_bar(const Bar&) override {
        const auto i = pine_bar_index();
        if (i == 0) {
            bind_trees();
            strategy_entry("A", true);
            return;
        }
        if (i != 1) return;
        require(live_position_size() > 0.0, "reversal ticket witness has a filled first side");
        seed_cohort("A");
        const auto broker_before = broker_state_hash();
        const auto source_before = source_hash();
        const auto requests_before = pending_order_count();
        capacity_failure("cohort_ids_total", [&] { cohorts().require_insert("B"); });
        require(broker_state_hash() == broker_before && source_hash() == source_before
                && pending_order_count() == requests_before
                && cohort_open().value == 2,
                "reversal cohort ticket refuses before the opposite side gets a member");
        strategy_entry("B", false);
        checked = true;
    }
    bool checked = false;
};

class CloseAllSecondSideTicketHost final : public TreeHost {
public:
    CloseAllSecondSideTicketHost()
        : TreeHost(owner(true, 1, 1, 1, 1), true, true, 2) {}
    void on_source_bar(const Bar&) override {
        const auto i = pine_bar_index();
        if (i == 0) {
            bind_trees();
            strategy_entry("A", true);
            return;
        }
        if (i != 1) return;
        require(live_position_size() > 0.0, "close-all ticket witness has a filled first side");
        strategy_close_all();
        seed_cohort("A");
        const auto broker_before = broker_state_hash();
        const auto source_before = source_hash();
        const auto requests_before = pending_order_count();
        capacity_failure("cohort_ids_total", [&] { cohorts().require_insert("B"); });
        require(broker_state_hash() == broker_before && source_hash() == source_before
                && pending_order_count() == requests_before
                && cohort_open().value == 2,
                "close-all second-side ticket refuses before the new cohort gets a member");
        strategy_entry("B", false);
        checked = true;
    }
    bool checked = false;
};

// An empty rank region cannot prevent a machine order from settling.
class RankHost final : public TreeHost {
public:
    explicit RankHost(bool byte_limit) : TreeHost(owner(true, 1, 1, byte_limit ? 1 : 0, 0)) {}
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            bind_trees();
            strategy_order("A", true, 1.0);
        }
        if (pine_bar_index() == 1) strategy_close("A");
    }
};

void cohort_capacity_and_order_settlement() {
    const auto bars = flat_tape(4);
    CohortRefusalHost cohorts;
    cohorts.run(bars.data(), static_cast<int>(bars.size()));
    require(cohorts.last_error().empty() && cohorts.checked,
            cohorts.last_error().empty() ? "cohort ingress ticket witness completed"
                                        : cohorts.last_error().c_str());
    ReversalCohortTicketHost reversal;
    reversal.run(bars.data(), static_cast<int>(bars.size()));
    require(reversal.last_error().empty() && reversal.checked,
            reversal.last_error().empty() ? "reversal cohort ticket witness completed"
                                         : reversal.last_error().c_str());
    CloseAllSecondSideTicketHost close_all;
    close_all.run(bars.data(), static_cast<int>(bars.size()));
    require(close_all.last_error().empty() && close_all.checked,
            close_all.last_error().empty() ? "close-all second-side cohort ticket witness completed"
                                          : close_all.last_error().c_str());
    for (const bool bytes : {false, true}) {
        RankHost ranks(bytes);
        ranks.run(bars.data(), static_cast<int>(bars.size()));
        // expectation corrected: 0 -> 1, because opening a lot no longer needs an adapter rank row.
        require(ranks.last_error().empty() && ranks.closed_trade_count() == 1
                && ranks.get_trade(0).entry_id == "A" && ranks.get_trade(0).qty == 1.0,
                "a trade settles without adapter rank rows or key bytes");
    }
}

// Exact cohort leaf witness over the real resident-table codec, in addition to
// the complete real-adapter folds above. This carrier has the production five
// scalar retired fields and uses the real OriginRoster, without private access.
struct LeafFacts {
    struct Record {
        std::uint64_t handle; std::int64_t cycle;
        std::uint64_t count, digest, sides;
    };
    no::CohortHandle handle{};
    source::OriginRoster origins;
    std::vector<no::RequestHandle> opened;
    std::map<std::uint64_t, double> units;
    std::int64_t cycle = 0;
    std::uint64_t sides = 0;
    Record retired_record() const noexcept {
        return {handle.value, cycle, origins.size(), origins.digest(), sides};
    }
    static LeafFacts restore_record(const Record& row) {
        LeafFacts facts;
        facts.handle.value = row.handle; facts.cycle = row.cycle; facts.sides = row.sides;
        facts.origins = source::OriginRoster::from_retired(static_cast<std::size_t>(row.count), row.digest);
        return facts;
    }
    bool spillable() const noexcept { return origins.members().empty() && opened.empty() && units.empty(); }
};
static_assert(sizeof(LeafFacts::Record) == 40, "Coh leaf uses the exact retired record");
using LeafTable = detail::DiskResidentIdTable<LeafFacts>;

std::uint64_t cohort_leaf(const LeafTable& table) {
    // Lexical cohort leaf then insertion-key leaf,
    // including the source hash's canonical generation 0 for opened handles.
    BrokerStateHashSink sink;
    sink.u(table.size());
    for (const auto& row : table.all_sorted()) {
        const auto& facts = row.second;
        sink.s(row.first); sink.u(facts.handle.value); sink.i(facts.cycle);
        sink.u(facts.origins.size()); sink.u(facts.origins.digest());
        sink.u(facts.opened.size());
        for (const auto& handle : facts.opened) {
            sink.s(handle.run.session_key); sink.u(0); sink.u(handle.incarnation);
        }
        sink.u(facts.sides); sink.u(facts.units.size());
        for (const auto& unit : facts.units) { sink.u(unit.first); sink.d(unit.second); }
    }
    sink.u(table.size());
    table.for_each_id([&](const auto& id) { sink.s(id); });
    return sink.h;
}

void isolated_cohort_leaves_match_with_retired_and_live_facts() {
    auto slab = owner(true, 4, 6, 0, 0);
    LeafTable disk, ram;
    ram.bind_scratch(slab, ScratchResource::cohort);
    ram.set_directory("/dev/null/no-cohort-leaf-fallback");
    const std::array<std::string, 4> ids{{"z", "a", "m", std::string("b\0x", 3)}};
    const auto populate = [&](LeafTable& table) {
        for (std::size_t i = 0; i < ids.size(); ++i) {
            LeafFacts facts;
            facts.handle.value = i + 1;
            auto row = table.emplace(ids[i], std::move(facts)).first;
            row->second.cycle = static_cast<std::int64_t>(i + 7);
            const no::RequestHandle origin{{"tree-leaf", 9}, 101 + i};
            row->second.origins.push_back(origin);
            row->second.sides = i % 2 + 1;
            if (i == 2) {
                row->second.opened.push_back(origin);
                row->second.units.emplace(origin.incarnation, 3.25);
            } else row->second.origins.retire_before(row->second.origins.size());
        }
        table.spill();
    };
    populate(disk); populate(ram);
    require(disk.resident_size() == 1 && ram.resident_size() == 1,
            "leaf witness contains three retired ids and one live pinned-by-exposure id");
    require(cohort_leaf(disk) == cohort_leaf(ram), "isolated lexical and insertion cohort leaves");
    for (auto* table : {&disk, &ram}) {
        const auto old = table->find("a");
        require(old != table->end() && old->second.handle.value == 2, "spilled cohort reuses its handle");
        const no::RequestHandle again{{"tree-leaf", 10}, 500};
        old->second.origins.push_back(again);
        old->second.opened.push_back(again);
        old->second.units.emplace(again.incarnation, 0.5);
    }
    require(cohort_leaf(disk) == cohort_leaf(ram), "recurring old id preserves the same cohort hash leaf");
    // Four ids have 1+1+1+3=6 bytes: 1+96*4+6=391, with no alignment gaps.
    require(slab->region(ScratchResource::cohort).logical_extent == 391,
            "cohort leaf witness exercises the actual packed Coh region");
}

class CorruptCohortHost final : public TreeHost {
public:
    explicit CorruptCohortHost(std::optional<std::uint64_t> reference)
        : TreeHost(owner(true, 1, 3, 0, 0)), reference_(reference) {}
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() != 0) return;
        bind_trees();
        // Restore the fixture's own retired record, independently of broker hashing.
        seed_cohort("old");
        cohorts().spill();
        require(slab()->region(ScratchResource::cohort).logical_extent == 100,
                "one old key uses 1+96+3 bytes");
        // First packed node is at 1; its 56-byte Links precede the handle.
        std::uint64_t handle = 0;
        slab()->read_at(ScratchResource::cohort, 57, &handle, sizeof handle);
        require(handle != 0, "real cohort record has a kernel-issued handle");
        if (!reference_) {
            clean_handle = restored_handle();
            checked = true;
            return;
        }
        const auto before = *reference_;
        const std::uint64_t invalid = 0;
        slab()->write_at(ScratchResource::cohort, 57, &invalid, sizeof invalid);
        bool io = false;
        try { (void)restored_handle(); }
        catch (const detail::AuxiliaryScratchIoError& error) {
            io = error.code().value() == EIO
                && classify_run_failure(error).code == RunFailureCode::scratch_io_failed;
        }
        require(io, "corrupt cohort restore is scratch I/O, with the original errno surface");
        slab()->write_at(ScratchResource::cohort, 57, &handle, sizeof handle);
        require(restored_handle() == before,
                "repair restores the exact original cohort handle");
        checked = true;
    }
    bool checked = false;
    std::optional<std::uint64_t> clean_handle;
private:
    std::uint64_t restored_handle() {
        const auto old = cohorts().find("old");
        require(old != cohorts().end(), "missing retired cohort");
        return old->second.handle.value;
    }
    const std::optional<std::uint64_t> reference_;
};

void corrupt_cohort_keeps_the_scratch_io_code() {
    const auto bars = flat_tape(2);
    CorruptCohortHost control(std::nullopt);
    control.run(bars.data(), static_cast<int>(bars.size()));
    require(control.last_error().empty() && control.checked && control.clean_handle.has_value(),
            "clean corrupt-record control completed");
    CorruptCohortHost host(*control.clean_handle);
    host.run(bars.data(), static_cast<int>(bars.size()));
    require(host.last_error().empty() && host.checked, "corrupt-record witness completed");
}

} // namespace tree_ram_fixture

int main() {
    try {
        tree_ram_fixture::isolated_cohort_leaves_match_with_retired_and_live_facts();
        tree_ram_fixture::multi_entry_and_global_child_order();
        tree_ram_fixture::reversal_witness_on_the_slab();
        tree_ram_fixture::reversal_cancels_the_old_lots_exit();
        tree_ram_fixture::all_twenty_eight_ids_close_once();
        tree_ram_fixture::cohort_capacity_and_order_settlement();
        tree_ram_fixture::corrupt_cohort_keeps_the_scratch_io_code();
        std::puts("test_adapter_tree_ram: disk/RAM trades, cohort folds and closing order");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "test_adapter_tree_ram: %s\n", error.what());
        return 1;
    }
}
