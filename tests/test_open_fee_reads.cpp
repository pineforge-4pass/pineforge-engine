#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// A script sizes its orders with its equity, so it asks for it on every bar.
// The answer holds the entry fees of the open lots. A lot's fee goes into the
// sum once, when the lot opens, and no later question reads that lot again.
//
// To see which lots a question reads, each open lot in turn gets another
// price, size and fee. Only an answer made from this lot changes.

namespace {
using namespace pineforge;

constexpr double missing = std::numeric_limits<double>::quiet_NaN();

bool same(double left, double right) { return std::memcmp(&left, &right, sizeof left) == 0; }

class Host final : public source::PineStrategyHost {
public:
    explicit Host(int lots) : lots_(lots) {
        source::PineStrategyConfig config;
        config.pyramiding = lots;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 100;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.1;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 0.01);
    }

    struct Question {
        std::string name;
        std::uint64_t lots_read = 0;
    };
    std::vector<Question> questions;
    std::uint64_t walk = 0, first_lot = 0;
    int bars = 0;

    std::size_t open_lots() const { return pyramid_entries_.size(); }

private:
    template<class Ask>
    std::uint64_t lots_read(Ask ask) {
        const double answer = ask();
        std::uint64_t read = 0;
        for (auto& lot : pyramid_entries_) {
            const double price = std::exchange(lot.price, lot.price + 50);
            const double units = std::exchange(lot.qty, lot.qty * 2);
            const double fee = std::exchange(lot.entry_commission_account, lot.entry_commission_account + 1000);
            read += !same(ask(), answer);
            lot.price = price;
            lot.qty = units;
            lot.entry_commission_account = fee;
        }
        return read;
    }

    // One lot is added on each bar until all are open. Then they are held.
    void on_source_bar(const Bar& bar) override {
        if (pine_bar_index() < lots_)
            strategy_entry("lot " + std::to_string(pine_bar_index()), true, missing, missing, 1);

        std::size_t next = 0;
        const auto count = [&](const char* name, auto ask) {
            if (next == questions.size()) questions.push_back({name});
            questions[next++].lots_read += lots_read(ask);
        };
        count("strategy.netprofit", [&] { return net_profit(); });
        count("strategy.equity", [&] { return current_equity() + open_profit(bar.close); });
        count("strategy.grossloss", [&] { return gross_loss(); });
        count("strategy.grossloss_percent", [&] { return grossloss_percent(); });
        count("strategy.default_entry_qty()", [&] { return default_entry_qty(bar.close); });
        count("strategy.openprofit", [&] { return open_profit(bar.close); });
        count("strategy.position_size", [&] { return signed_position_size(); });
        count("strategy.position_avg_price", [&] { return position_avg_price(); });
        count("strategy.max_contracts_held_all", [&] { return max_contracts_held_all(); });
        count("strategy.opentrades.capital_held", [&] { return open_trades_capital_held(); });

        // Two questions with a known count show that a read is seen.
        walk += lots_read([&] { return open_entry_fees(pyramid_entries_); });
        first_lot += lots_read([&] { return open_trade_profit(0); });
        ++bars;
    }

    const int lots_;
};

bool check(int lots, int bars) {
    std::vector<Bar> tape;
    for (int i = 0; i < bars; ++i) {
        const double open = 100.0 + i % 7;
        tape.push_back({open, open + 3, open - 2, open + 1, 1, INT64_C(1700000000000) + INT64_C(60000) * i});
    }
    Host host(lots);
    host.run(tape.data(), bars);
    // The order of bar i fills at the next open, so i lots are open on bar i.
    const auto walk = static_cast<std::uint64_t>(lots * (lots - 1) / 2 + (bars - lots) * lots);
    const auto first_lot = static_cast<std::uint64_t>(bars - 1);
    if (!host.last_error().empty() || host.bars != bars || host.open_lots() != static_cast<std::size_t>(lots)
        || host.walk != walk || host.first_lot != first_lot) {
        std::cerr << "NOT COMPARED " << lots << " lots on " << bars << " bars: expected " << walk << " lots read by a walk, "
                  << first_lot << " by the first lot's profit and no error, got " << host.walk << ", " << host.first_lot
                  << ", " << host.open_lots() << " open lots on " << host.bars << " bars, '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (const auto& question : host.questions) {
        if (question.lots_read <= static_cast<std::uint64_t>(lots)) continue;
        std::cerr << "FAIL " << question.name << " with " << lots << " lots on " << bars << " bars: expected at most "
                  << lots << " lots read, got " << question.lots_read << '\n';
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    const bool few = check(10, 50), many = check(40, 200);
    return few && many ? 0 : 1;
}
