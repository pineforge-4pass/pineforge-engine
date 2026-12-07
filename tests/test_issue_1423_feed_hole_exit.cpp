// #1423: a request bucket that receives a single finer bar. The class is
// chart-close bucket completion: an intraday request bucket completes on the
// calling chart bar whose close reaches the bucket end, measured on
// TradingView with owned scripts (2026-09-05). The engine applied that rule
// only from a bucket's second input, so a bucket with one input returned the
// previous value for one more chart bar and the close filled a bar late.
//
// The candles below are built here, not read from a chart; each row expects
// the fill that rule gives. Rows (main):
//   "single minute before hole" is the rule instance: its 09:30 bucket holds
//     one minute and completes on the 09:30 chart close.
//   "continuous feed" is the control: the same prices with every chart bar
//     and minute present, where the rule already applied.
//   "false on last bar" is a second control: its one-minute 09:30 bucket
//     keeps the signal, so the first false comes from the full 09:45 bucket,
//     on the last bar before the absent slots.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t start = 1'707'123'600'000;  // 2024-02-05 09:00 UTC
constexpr std::int64_t at(int slot) { return start + slot * 15 * minute; }

class Strategy final : public source::PineStrategyHost {
public:
    Strategy() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1200");
        fixture_configuration().default_qty_type = static_cast<int>(QtyType::FIXED);
        fixture_configuration().default_qty_value = 1;
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "15", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (id == 0 && complete) above_ = bar.close > 100;
    }
    void on_source_bar(const Bar& bar) override {
        if (above_ && !previous_) strategy_entry("L", true);
        if (!above_) {
            if (previous_ && first_false == 0) first_false = bar.timestamp;
            strategy_close("L");
        }
        previous_ = above_;
    }

    std::int64_t first_false = 0;
private:
    bool above_ = false, previous_ = false;
};

struct Candle {
    int slot;
    double price;
    int minutes_traded = 15;
};

bool compare(const char* name, std::initializer_list<Candle> candles,
             int signal_slot, int exit_slot, double exit_price) {
    std::vector<Bar> chart, finer;
    for (const auto& candle : candles) {
        const double p = candle.price;
        const auto t = at(candle.slot);
        chart.push_back({p, p, p, p, double(candle.minutes_traded), t});
        for (int i = 0; i < candle.minutes_traded; ++i)
            finer.push_back({p, p, p, p, 1.0, t + i * minute});
    }

    Strategy strategy;
    if (!strategy.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "1")) {
        std::cerr << "NOT COMPARED " << name << ": minute feed refused, expected installed: "
                  << strategy.last_error() << '\n';
        return false;
    }
    strategy.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    if (!strategy.last_error().empty() || strategy.trade_count() != 1) {
        std::cerr << "NOT COMPARED " << name << ": error='" << strategy.last_error()
                  << "' (expected none), trades=" << strategy.trade_count() << " (expected 1)\n";
        return false;
    }
    const Trade trade = strategy.get_trade(0);
    if (strategy.first_false != at(signal_slot)
        || trade.entry_time != at(1) || trade.entry_price != 120
        || trade.exit_time != at(exit_slot) || trade.exit_price != exit_price) {
        std::cerr << "FAIL " << name << ": first false=" << strategy.first_false
                  << " (expected " << at(signal_slot) << "), entry=" << trade.entry_time
                  << '@' << trade.entry_price << " (expected " << at(1) << "@120), exit="
                  << trade.exit_time << '@' << trade.exit_price << " (expected "
                  << at(exit_slot) << '@' << exit_price << ")\n";
        return false;
    }
    return true;
}
}  // namespace

int main() {
    // Rule instance: chart-close completion of a one-input bucket.
    // 09:00 closes above 100: buy at 09:15 @120. The sole 09:30 minute
    // closes at 90: sell at 09:45 @80, before the three absent slots.
    const bool singleton = compare("single minute before hole",
        {{0, 110}, {1, 120}, {2, 90, 1}, {3, 80}, {7, 70}, {8, 70}}, 2, 3, 80);

    // Control: every bucket has many inputs, so the rule applied before.
    // Same prices through the exit, now with every chart bar and minute:
    // buy at 09:15 @120, lose the trigger at 09:30, sell at 09:45 @80.
    const bool dense = compare("continuous feed",
        {{0, 110}, {1, 120}, {2, 90}, {3, 80}, {4, 80}, {5, 80}, {6, 80},
         {7, 70}, {8, 70}}, 2, 3, 80);

    // Control: the one-input bucket does not change the signal here.
    // Buy at 09:15 @120. The lone minute at 09:30 is still above 100.
    // The first false is 09:45; the next printed open is 10:45 @70.
    const bool last = compare("false on last bar",
        {{0, 110}, {1, 120}, {2, 110, 1}, {3, 80}, {7, 70}, {8, 70}}, 3, 7, 70);
    return singleton && dense && last ? 0 : 1;
}
