// A coarser request bucket that holds a single finer input and opens while the
// bucket before it is still pending. The class is chart-close bucket
// completion: an intraday request bucket completes on the calling chart bar
// whose close reaches the bucket end. The engine applies that rule to a
// one-input bucket only when the bucket before it was already complete; when
// that bucket is still pending, the one input completes the earlier bucket
// and the one-input bucket waits for the next input, so the chart sees the
// earlier bucket's value for one more printed bar.
// TradingView shows this pattern in a reference run on a sparse feed, with the
// same chart-close rule as the one-input bucket of the feed-hole case.
//
// The candles below are built here, not read from a chart. The request is
// twice the chart's timeframe, fed from a one-minute feed. Rows (main):
//   "one-input bucket after a pending bucket" is the rule instance: the 09:30
//     bucket prints only its first chart bar, so it is still pending when the
//     10:00 bucket's single minute prints in its second chart bar, whose close
//     is that bucket's end.
//   "one-input bucket after a complete bucket" is the control: the 09:30
//     bucket prints both chart bars and completes, then the same single minute.
//   "two inputs after a pending bucket" is a second control: the 09:30 bucket
//     is pending as in the rule instance, and the 10:00 bucket prints two
//     minutes in the same chart bar.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t start = 1'707'123'600'000;  // 2024-02-05 09:00 UTC, an invented day
constexpr std::int64_t at(int slot) { return start + slot * 15 * minute; }

class Strategy final : public source::PineStrategyHost {
public:
    Strategy() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500");
        fixture_configuration().default_qty_type = static_cast<int>(QtyType::FIXED);
        fixture_configuration().default_qty_value = 1;
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "30", input_tf_, false, false);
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
        || trade.entry_time != at(2) || trade.entry_price != 130
        || trade.exit_time != at(exit_slot) || trade.exit_price != exit_price) {
        std::cerr << "FAIL " << name << ": first false=" << strategy.first_false
                  << " (expected " << at(signal_slot) << "), entry=" << trade.entry_time
                  << '@' << trade.entry_price << " (expected " << at(2) << "@130), exit="
                  << trade.exit_time << '@' << trade.exit_price << " (expected "
                  << at(exit_slot) << '@' << exit_price << ")\n";
        return false;
    }
    std::cout << "PASS " << name << '\n';
    return true;
}
}  // namespace

int main() {
    // Rule instance. The 09:00 bucket (both chart bars) closes at 120: buy at
    // 09:30 @130. The 09:30 bucket prints only 09:30 and stays pending. The
    // 10:00 bucket prints one minute in the 10:15 chart bar, at 90; that bar's
    // close is the bucket's end, so the signal is false on 10:15 and the close
    // fills at the next printed open, 11:00 @80.
    const bool pending = compare("one-input bucket after a pending bucket",
        {{0, 110}, {1, 120}, {2, 130}, {5, 90, 1}, {8, 80}, {9, 70}, {10, 70}}, 5, 8, 80);

    // Control: the 09:30 bucket prints 09:30 and 09:45 and completes on 09:45,
    // so the one-minute 10:00 bucket is tested on its own chart close (the
    // feed-hole rule) and the signal is false on 10:15 as above.
    const bool complete = compare("one-input bucket after a complete bucket",
        {{0, 110}, {1, 120}, {2, 130}, {3, 130}, {5, 90, 1}, {8, 80}, {9, 70}, {10, 70}},
        5, 8, 80);

    // Control: the 09:30 bucket is pending as in the rule instance; the 10:00
    // bucket prints two minutes in the 10:15 chart bar, so its second minute
    // completes it on that bar's close and the signal is false on 10:15.
    const bool two = compare("two inputs after a pending bucket",
        {{0, 110}, {1, 120}, {2, 130}, {5, 90, 2}, {8, 80}, {9, 70}, {10, 70}}, 5, 8, 80);
    return pending && complete && two ? 0 : 1;
}
