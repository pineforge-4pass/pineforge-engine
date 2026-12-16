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

// Divide the budget by the cost of one step. Express both amounts in
// millionths so integer division gives the whole step count.
constexpr std::int64_t steps(std::int64_t budget, std::int64_t cost_per_unit) {
    return budget * 10'000 / cost_per_unit;
}

// Each budget lies about half a step above a whole binary fraction of a
// unit (sixteenths, such as 312.5625), so the expected units are exact and
// no step count sits on a boundary.
constexpr Entry entries[]{
    // 140% of 919934.0971429 is 1287907.73600006, or 1287907.736 to ten
    // digits. The sell uses 4120.48 at the call (the close less two ticks),
    // or 4121.304096 including 0.02 percent: 312.5 units, against 312.5625
    // without the fee.
    {"C", false, 919934.0971429, 140, 45, 45, 2, CommissionType::PERCENT, 0.02,
     {bar(411900, 412300, 411700, 412050, 60000), bar(412050, 412600, 411950, 412500, 120000)},
     412048, steps(1'287'907'736'000, 4'121'304'096), steps(1'287'907'736'000, 4'120'480'000)},
    // 96% of 1089622.3218754 is 1046037.429 to ten digits. The buy uses
    // 2587.20 (the close plus three ticks, one tick above the fill) plus
    // 0.40 per contract: 404.25 units, against 404.3125 without the fee.
    {"B", true, 1089622.3218754, 96, 90, 95, 3, CommissionType::CASH_PER_CONTRACT, 0.4,
     {bar(258530, 258910, 258470, 258717, 60000), bar(258716, 259040, 258650, 258880, 120000)},
     258719, steps(1'046'037'429'000, 2'587'600'000), steps(1'046'037'429'000, 2'587'200'000)},
    // 95% of 957897.6065264 is 910002.7262 to ten digits; less one fee of
    // 7.72 it is 909995.0062. Both budgets use 123.52 per unit (the close
    // plus four ticks): 7367.1875 units, against 7367.25 without the fee.
    {"C", true, 957897.6065264, 95, 35, 65, 4, CommissionType::CASH_PER_ORDER, 7.72,
     {bar(12331, 12356, 12322, 12348, 60000), bar(12348, 12383, 12340, 12371, 120000)},
     12352, steps(909'995'006'200, 123'520'000), steps(910'002'726'200, 123'520'000)},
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
