// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iomanip>
#include <iostream>

namespace {
using namespace pineforge;

constexpr double tick = 0.01;
constexpr double step = 0.0001;

struct Entry {
    const char* id;
    bool buy;
    double capital, percent;
    int long_margin, short_margin, slippage;
    CommissionType commission;
    double fee;
    Bar bars[2];
    int fill_ticks;
    std::int64_t share_steps, cash_steps;
};

constexpr Bar bar(int open, int high, int low, int close, std::int64_t time) {
    return {open * tick, high * tick, low * tick, close * tick, 1, time};
}

// Rule 18: divide the budget by the cost of one step. Express both
// amounts in millionths so integer division gives the whole step count.
constexpr std::int64_t steps(std::int64_t budget, std::int64_t cost_per_unit) {
    return budget * 10'000 / cost_per_unit;
}

constexpr Entry entries[]{
    // order_link_margin.inc:295. 150% gives 1498057.836. The sell uses
    // 3356.88 at the call, or 3357.215688 including 0.01 percent.
    {"C", false, 998705.2242285, 150, 50, 50, 1, CommissionType::PERCENT, 0.01,
     {bar(334961, 335949, 334917, 335689, 60000), bar(335689, 336802, 335456, 336181, 120000)},
     335688, steps(1'498'057'836'000, 3'357'215'688), steps(1'498'057'836'000, 3'356'880'000)},
    // order_link_margin.inc:179. 99% gives 991921.9989. The buy uses
    // 3345.86 (one tick above the fill) plus 0.50 per contract.
    {"B", true, 1001941.41306, 99, 100, 100, 1, CommissionType::CASH_PER_CONTRACT, 0.5,
     {bar(333993, 334700, 333913, 334585, 60000), bar(334584, 335020, 334419, 334889, 120000)},
     334585, steps(991'921'998'900, 3'346'360'000), steps(991'921'998'900, 3'345'860'000)},
    // order_link_margin.inc:225. 100% less one fee of 2.50 gives
    // 1007654.567. Both budgets use 3668.02 per unit.
    {"C", true, 1007657.0672719998, 100, 40, 70, 2, CommissionType::CASH_PER_ORDER, 2.5,
     {bar(367182, 367558, 366618, 366800, 60000), bar(366800, 368964, 366760, 368734, 120000)},
     366802, steps(1'007'654'567'000, 3'668'020'000), steps(1'007'657'067'000, 3'668'020'000)},
};

class Host final : public source::PineStrategyHost {
public:
    Host(const Entry& entry, QtyType kind, double size) : entry_(entry) {
        source::PineStrategyConfig config;
        config.initial_capital = entry.capital;
        config.default_qty_type = static_cast<int>(kind);
        config.default_qty_value = size;
        config.margin_long = entry.long_margin;
        config.margin_short = entry.short_margin;
        config.slippage = entry.slippage;
        config.commission_type = static_cast<int>(entry.commission);
        config.commission_value = entry.fee;
        configure_pine_strategy(config);
        set_syminfo_mintick(tick);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", step);
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry(entry_.id, entry_.buy);
    }

private:
    const Entry& entry_;
};

bool check(const Entry& entry, QtyType kind, double size, std::int64_t expected_steps) {
    Host host(entry, kind, size);
    host.run(entry.bars, 2, "1", "1");
    if (host.last_run_status() || !host.last_error().empty() ||
        host.script_bars_processed() != 2) {
        std::cerr << "NOT COMPARED: fee " << entry.fee << " size " << size
                  << " status " << host.last_run_status() << "/0 error '" << host.last_error()
                  << "'/'' bars " << host.script_bars_processed() << "/2\n";
        return false;
    }
    const auto lots = host.native_open_lots(entry.bars[1].close);
    if (lots.size() != 1) {
        std::cerr << "NOT COMPARED: fee " << entry.fee << " size " << size
                  << " open lots " << lots.size() << "/1\n";
        return false;
    }
    const auto& lot = lots.front();
    const double units = (entry.buy ? expected_steps : -expected_steps) * step;
    const double price = entry.fill_ticks * tick;
    if (lot.entry_price == price && lot.signed_units == units) return true;
    std::cerr << "FAIL: fee " << entry.fee << " size " << size << " expected "
              << units << '@' << price << ", got " << lot.signed_units << '@' << lot.entry_price << '\n';
    return false;
}
} // namespace

int main() {
    std::cerr << std::setprecision(17);
    bool ok = true;
    for (const auto& entry : entries) {
        ok &= check(entry, QtyType::PERCENT_OF_EQUITY, entry.percent, entry.share_steps);
        // Derived controls: give the gross budget as cash, then its units
        // directly. Neither default reserves an opening commission.
        ok &= check(entry, QtyType::CASH, entry.capital * entry.percent / 100, entry.cash_steps);
        ok &= check(entry, QtyType::FIXED, entry.cash_steps * step, entry.cash_steps);
    }
    return ok ? 0 : 1;
}
