// Compare completed exit pairs on disk and in memory.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/detail/id_pair_store.hpp>
#include "order_link_replay.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <unistd.h>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNa = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t kStart = 1736121600000LL;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
bool same_bits(double left, double right) {
    std::uint64_t a = 0, b = 0;
    std::memcpy(&a, &left, sizeof(a));
    std::memcpy(&b, &right, sizeof(b));
    return a == b;
}
struct ScratchDirectory {
    std::string path = "/tmp/pineforge-auxiliary-test-XXXXXX";
    ScratchDirectory() {
        require(::mkdtemp(path.data()) != nullptr, "create adapter test directory");
    }
    ~ScratchDirectory() { ::rmdir(path.c_str()); }
};

class UniqueEntryHost final : public source::PineStrategyHost {
public:
    UniqueEntryHost(int cycles, int period, bool long_ids, bool memory, const std::string& directory)
        : cycles_(cycles), period_(period), long_ids_(long_ids) {
        consumed_.set_directory(directory);
        if (memory) reset_to_memory_auxiliary_tables();
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 4.0;
        config.pyramiding = 1;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        set_broker_state_hash_recording(true);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        const int cycle = bar / 6;
        if (cycle >= cycles_) return;
        const auto ordinal = period_ == 0 ? cycle : cycle % period_;
        const auto id = std::string(long_ids_ ? "long-unique-entry-" : "E")
            + std::to_string(ordinal);
        const auto exit_id = cycle % 3 == 0 ? "shared-exit" : "half-" + id;
        if (bar % 6 == 0) strategy_entry(id, true, kNa, kNa, 4.0);
        if (bar % 6 == 1 || bar % 6 == 3)
            strategy_exit(exit_id, id, 100.5, 99.5, kNa, kNa, kNa, 50.0);
        const auto& run = source::OrderLinkTest::active(link_);
        if (bar % 6 >= 2 && bar % 6 <= 4) {
            const auto& lots = run.machine.lots();
            require(lots.size() == 1 && lots.front().id == id
                    && lots.front().steps * run.market.step == 2.0
                    && run.machine.done(lots.front()) == std::vector<std::string>{exit_id}
                    && lots.front().exits.empty(), "partial exit spent twice or lost its residual lot");
            if (bar % 6 == 2) {
                // This table owns a separate directory. Open its files
                // outside the run pool so that directory is actually used.
                const detail::ScratchRun::Scope independent(nullptr);
                consumed_.insert_or_assign(exit_id + '\x1f' + id, cycle);
            }
        }
        if (bar % 6 == 4 && live_position_size() > 0.0) strategy_close(id);
        observations_.push_back(completed_cycle(exit_id, id));
    }

    const std::vector<std::uint64_t>& hashes() const { return broker_state_hashes_; }
    std::uint64_t auxiliary_disk_bytes() const { return consumed_.disk_bytes(); }
    std::optional<std::int64_t> completed_cycle(const std::string& exit, const std::string& entry) const {
        return consumed_.lookup(exit + '\x1f' + entry);
    }
    const auto& observations() const { return observations_; }
    void clear_observations() {
        consumed_.clear();
        observations_.clear();
    }
    void reset_to_memory_auxiliary_tables() {
        clear_observations();
        consumed_.fixture_use_memory_reference();
    }

private:
    detail::IdPairStore<std::int64_t, true> consumed_;
    std::vector<std::optional<std::int64_t>> observations_;
    int cycles_;
    int period_;
    bool long_ids_;
};

std::vector<Bar> tape(int cycles) {
    std::vector<Bar> bars;
    bars.reserve(static_cast<std::size_t>(cycles * 6 + 8));
    for (int i = 0; i < cycles * 6 + 8; ++i)
        bars.push_back({100.0, 101.0, 99.0, 100.0, 1000.0, kStart + i * 60000LL});
    return bars;
}

void compare_trade(const Trade& a, const Trade& b) {
    require(a.entry_time == b.entry_time && a.exit_time == b.exit_time
            && a.entry_bar_index == b.entry_bar_index && a.exit_bar_index == b.exit_bar_index
            && a.entry_id == b.entry_id && a.exit_id == b.exit_id
            && a.entry_comment == b.entry_comment && a.exit_comment == b.exit_comment
            && a.entry_incarnation == b.entry_incarnation && a.is_long == b.is_long
            && a.open_at_end == b.open_at_end && a.exit_from_bracket == b.exit_from_bracket
            && a.close_cause == b.close_cause,
            "disk/reference trade identity and metadata match");
    require(same_bits(a.entry_price, b.entry_price) && same_bits(a.exit_price, b.exit_price)
            && same_bits(a.qty, b.qty) && same_bits(a.pnl, b.pnl) && same_bits(a.pnl_pct, b.pnl_pct)
            && same_bits(a.commission, b.commission) && same_bits(a.max_runup, b.max_runup)
            && same_bits(a.max_drawdown, b.max_drawdown),
            "disk/reference trade doubles match bit for bit");
}

void differential(int cycles, int period, bool long_ids) {
    ScratchDirectory scratch;
    UniqueEntryHost disk(cycles, period, long_ids, false, scratch.path);
    UniqueEntryHost memory(cycles, period, long_ids, true, scratch.path);
    const auto bars = tape(cycles);
    for (int run = 0; run < 2; ++run) {
        disk.clear_observations();
        memory.clear_observations();
        disk.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        memory.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        require(disk.last_error().empty() && memory.last_error().empty(),
                "both adapter runs complete");
        require(disk.trade_count() == cycles * 2 && disk.trade_count() == memory.trade_count(),
                "each cycle closes one partial exit and the remainder");
        for (int i = 0; i < disk.trade_count(); ++i) compare_trade(disk.get_trade(i), memory.get_trade(i));
        require(!disk.hashes().empty() && disk.hashes() == memory.hashes(),
                "every recorded broker hash is identical");
        require(disk.broker_state_hash() == memory.broker_state_hash(),
                "final complete broker hash is identical");
        require(disk.observations() == memory.observations(),
                "completed exit pairs agree throughout the run");
        require(disk.auxiliary_disk_bytes() > 0 && memory.auxiliary_disk_bytes() == 0,
                "differential actually compares disk and in-memory tables");
        const auto first = long_ids ? "long-unique-entry-0" : "E0";
        const auto completed = disk.completed_cycle("shared-exit", first);
        require(completed && completed == memory.completed_cycle("shared-exit", first),
                "first exit/entry pair is still present after many other ids");
    }
}

void directory_failure_is_a_typed_run_failure() {
    ScratchDirectory scratch;
    UniqueEntryHost disk(4, 0, true, false, scratch.path + "/missing");
    const auto bars = tape(4);
    disk.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    require(!disk.last_error().empty(), "configured scratch failure ends the run");
    require(run_failure_value_of(disk).code == RunFailureCode::scratch_io_failed,
            "scratch IO failure is scratch_io_failed at the public run boundary");
}

void host_reset_permits_backend_selection() {
    ScratchDirectory scratch;
    UniqueEntryHost reused(8, 0, true, false, scratch.path);
    UniqueEntryHost reference(8, 0, true, true, scratch.path);
    const auto bars = tape(8);
    reused.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    require(reused.last_error().empty() && reused.trade_count() > 0
            && reused.auxiliary_disk_bytes() > 0,
            "use a real host's disk tables before resetting to the memory backend");
    reused.reset_to_memory_auxiliary_tables();
    require(reused.auxiliary_disk_bytes() == 0,
            "reset closes every auxiliary scratch file before fixture backend selection");
    reused.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    reference.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    require(reused.last_error().empty() && reference.last_error().empty()
            && reused.trade_count() > 0 && reused.trade_count() == reference.trade_count(),
            "reset host and fresh memory host both complete the same trades");
    for (int i = 0; i < reused.trade_count(); ++i)
        compare_trade(reused.get_trade(i), reference.get_trade(i));
    require(!reused.hashes().empty() && reused.hashes() == reference.hashes()
            && reused.broker_state_hash() == reference.broker_state_hash()
            && reused.observations() == reference.observations()
            && reused.auxiliary_disk_bytes() == 0 && reference.auxiliary_disk_bytes() == 0,
            "backend selection after reset preserves all trades, hashes and completed pairs");
}
} // namespace

int main() {
    try {
        host_reset_permits_backend_selection();
        differential(256, 0, false);
        differential(256, 0, true);
        differential(320, 31, true);
        differential(64, 1, false);
        directory_failure_is_a_typed_run_failure();
        std::puts("test_adapter_auxiliary_disk: trades, hashes, recurrence and reset agree");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "test_adapter_auxiliary_disk: %s\n", error.what());
        return 1;
    }
}
