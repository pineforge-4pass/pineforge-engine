// The same runs with their scratch tables on disk and in bounded memory.
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <pineforge/source/pine_strategy_host.hpp>
#include "order_link_replay.hpp"

namespace tree_ram_fixture {
using namespace pineforge;
using detail::ScratchManifest;
using detail::ScratchResource;
constexpr double kNa = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1736121600000LL;

void require(bool value, const char* why) {
    if (!value) throw std::runtime_error(why);
}
bool same_bits(double left, double right) {
    return std::memcmp(&left, &right, sizeof left) == 0;
}
std::optional<ScratchManifest> table_limits(bool ram, std::uint64_t rows, std::uint64_t bytes,
                                            std::uint64_t ranks, std::uint64_t rank_bytes) {
    if (!ram) return {};
    ScratchManifest manifest;
    manifest.U = rows; manifest.B_U = bytes;
    manifest.V = ranks; manifest.B_V = rank_bytes;
    return manifest;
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
    explicit TreeHost(const std::optional<ScratchManifest>& limits, bool recording = true,
                      bool process_on_close = false, int pyramiding = 4)
        : bounded_(limits.has_value()) {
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
        if (limits) {
            pf_scratch_tables_v1 policy{};
            policy.struct_size = sizeof policy;
            policy.version = 1;
            policy.backend = PF_SCRATCH_TABLE_BOUNDED_MEMORY;
            policy.U = limits->U;
            policy.B_U = limits->B_U;
            policy.V = limits->V;
            policy.B_V = limits->B_V;
            // Reserve nonempty index regions so an unwanted bind is observable.
            policy.K_e = limits->U;
            policy.K_c = limits->U;
            require(set_scratch_tables_v1(&policy) == 0, "select bounded host scratch");
        }
    }
    // At the first bar of a run, before anything is read.
    void check_tables() {
        const auto& run = scratch_tables_for_run();
        require(bool(run) == bounded_, bounded_
                ? "NOT COMPARED: expected bounded scratch, got disk"
                : "NOT COMPARED: expected disk scratch, got bounded");
        if (run) {
            for (const auto index : {ScratchResource::erased_index, ScratchResource::consumed_index}) {
                const auto& region = run->region(index);
                require(region.capacity > 0, "NOT COMPARED: index capacity=0, expected positive");
                require(region.logical_extent == 0, "begin materialized an unused order index");
            }
        }
        reads.clear(); source_reads.clear();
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
    std::vector<std::uint64_t> reads, source_reads;
private:
    bool bounded_;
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
    explicit MultiHost(bool ram) : TreeHost(table_limits(ram, 3, 3, 3, 3), true, true) {
        // ANY lets each child close its own lot, exposing the book's order.
        fixture_configuration().close_entries_rule_any = true;
    }
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) check_tables();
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
    ReversalHost(bool ram, bool recording)
        : TreeHost(table_limits(ram, 5, 6, 5, 6), recording, false, 2) {}
    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i == 0) { check_tables(); reversals = 0; last_side_ = 0; }
        const double position = live_position_size();
        // The run keeps the five ids and the open lots, and nothing of the lots it has closed.
        const auto& run = source::OrderLinkTest::active(link_);
        const auto& book = run.machine.state();
        require(book.seen.size() <= 5 && book.seen_at.size() == book.seen.size()
                && book.lots.size() == run.entry_lots.size()
                && run.openings.size() <= book.lots.size() + run.entry_lots.size(),
                "turn retained stale tickets or duplicated an id");
        for (const auto& lot : book.lots)
            require((lot.steps > 0) == (position > 0.0) && lot.exits.size() <= 1,
                    "turn retained an opposite lot or stale bracket");
        if (position != 0.0) {
            const int side = position > 0.0 ? 1 : -1;
            if (last_side_ != 0 && side != last_side_) ++reversals;
            last_side_ = side;
        }
        // Entries, orders, brackets and closes that turn the position again and again.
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

void reversal_witness_in_both_modes() {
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
    explicit OrphanHost(bool ram) : TreeHost(table_limits(ram, 3, 5, 2, 2)) {}
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) {
            check_tables();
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
    explicit CutoffHost(bool ram) : TreeHost(table_limits(ram, 28, 91, 27, 27), true, true, 32) {}
    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == 0) check_tables();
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

// An empty rank region cannot prevent a machine order from settling.
class RankHost final : public TreeHost {
public:
    explicit RankHost(bool byte_limit)
        : TreeHost(table_limits(true, 1, 1, byte_limit ? 1 : 0, 0)) {}
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            check_tables();
            strategy_order("A", true, 1.0);
        }
        if (pine_bar_index() == 1) strategy_close("A");
    }
};

void a_trade_settles_without_rank_rows() {
    const auto bars = flat_tape(4);
    for (const bool bytes : {false, true}) {
        RankHost ranks(bytes);
        ranks.run(bars.data(), static_cast<int>(bars.size()));
        // expectation corrected: 0 -> 1, because opening a lot no longer needs an adapter rank row.
        require(ranks.last_error().empty() && ranks.closed_trade_count() == 1
                && ranks.get_trade(0).entry_id == "A" && ranks.get_trade(0).qty == 1.0,
                "a trade settles without adapter rank rows or key bytes");
    }
}

} // namespace tree_ram_fixture

int main() {
    try {
        tree_ram_fixture::multi_entry_and_global_child_order();
        tree_ram_fixture::reversal_witness_in_both_modes();
        tree_ram_fixture::reversal_cancels_the_old_lots_exit();
        tree_ram_fixture::all_twenty_eight_ids_close_once();
        tree_ram_fixture::a_trade_settles_without_rank_rows();
        std::puts("test_adapter_tree_ram: disk/RAM trades, state hashes and closing order");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "test_adapter_tree_ram: %s\n", error.what());
        return 1;
    }
}
