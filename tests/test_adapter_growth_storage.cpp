// Check a script's live book while a keeper remains open: closed ids leave it,
// and its storage does not grow with their number.
#include <pineforge/source/pine_strategy_host.hpp>
#include "order_link_replay.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace growth_fixture {
using namespace pineforge;
constexpr double kNa = std::numeric_limits<double>::quiet_NaN();

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class SettlementHost final : public source::PineStrategyHost {
public:
    explicit SettlementHost(int cycles) : cycles_(cycles) {
        source::PineStrategyConfig config;
        config.initial_capital = 1000000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 2;
        config.close_entries_rule_any = true;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
    }
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            strategy_entry("keeper", true, kNa, kNa, 1.0);
            return;
        }
        const int cycle = (bar - 1) / 4;
        if (cycle >= cycles_) return;
        const auto id = "settled-" + std::to_string(cycle);
        const auto& run = source::OrderLinkTest::active(link_);
        const auto& lots = run.machine.lots();
        const int phase = (bar - 1) % 4;
        require(lots.size() == (phase == 1 ? 2u : 1u) && lots.front().id == "keeper"
                && run.openings.size() == lots.size() && run.entry_lots.size() == lots.size(),
                "settled ids accumulated in the live book");
        if (phase == 1) {
            require(lots.back().id == id, "wrong transient opening");
            if (!cycle) {
                buckets_ = run.openings.bucket_count();
                capacity_ = run.entry_lots.capacity();
            }
            require(run.openings.bucket_count() == buckets_ && run.entry_lots.capacity() == capacity_,
                    "two live tickets grew storage with completed ids");
            closing_ = lots.back().number;
        }
        if (phase == 2)
            require(closing_ && !run.openings.count(closing_), "closed ticket remained held");
        if ((bar - 1) % 4 == 0) strategy_entry(id, true, kNa, kNa, 1.0);
        if ((bar - 1) % 4 == 1)
            strategy_exit("exit-" + id, id, 100.5, kNa, kNa, kNa, kNa, 100.0);
    }
    double keeper_units() const {
        const auto& run = source::OrderLinkTest::active(link_);
        const auto& lots = run.machine.lots();
        require(lots.size() == 1 && lots.front().id == "keeper", "lost keeper");
        return lots.front().steps * run.market.step;
    }
private:
    int cycles_;
    std::uint64_t closing_ = 0;
    std::size_t buckets_ = 0, capacity_ = 0;
};

void closed_ids_leave_the_live_book() {
    const int cycles = 32;
    std::vector<Bar> bars;
    for (int i = 0; i < cycles * 4 + 8; ++i)
        bars.push_back({100.0, 101.0, 99.0, 100.0, 1000.0, 1736121600000LL + i * 60000LL});
    SettlementHost host(cycles);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    require(host.last_error().empty(), "live settlement run completes");
    require(host.trade_count() == cycles, "every distinct id settles its real trade");
    require(host.keeper_units() > 0.0, "the keeper stays live while the other ids close");
}
} // namespace growth_fixture

int main() {
    try {
        growth_fixture::closed_ids_leave_the_live_book();
        std::puts("test_adapter_growth_storage: closed ids leave the live book");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "test_adapter_growth_storage: %s\n", error.what());
        return 1;
    }
}
