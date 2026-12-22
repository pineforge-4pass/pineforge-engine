// SPDX-License-Identifier: Apache-2.0
// A risk exit takes the balance left by the entire round of fills.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <exception>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <string>

namespace {
using namespace pineforge;

constexpr Bar bar(int slot, double open, double high, double low, double close) {
    constexpr std::int64_t start = 20'000LL * 86'400'000;
    return {open, high, low, close, 1, start + slot * 900'000};
}

constexpr Bar flat(int slot, double price) {
    return bar(slot, price, price, price, price);
}

struct Order {
    int bar;
    const char* id;
    bool buy;
    int units;
    double limit = std::numeric_limits<double>::quiet_NaN();
};

struct Expected {
    const char* entry;
    const char* exit;
    int units;
    int first, last;
    double buy, sell;
};

enum class Setup { Reentry, Cuts, Drawdown };

struct Case {
    const char* name;
    Setup setup;
    std::initializer_list<Bar> bars;
    std::initializer_list<Order> orders;
    std::uint64_t fills;
    std::initializer_list<Expected> trades;
};

struct Book final : source::PineStrategyHost {
    explicit Book(const Case& test) : orders(test.orders) {
        source::PineStrategyConfig config;
        config.process_orders_on_close = test.setup != Setup::Drawdown;
        config.margin_long = config.margin_short = test.setup == Setup::Reentry ? 100 : 0;
        if (test.setup == Setup::Reentry) {
            config.initial_capital = 100'000'000;
            config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
            config.commission_value = 10'000'000;
        } else if (test.setup == Setup::Cuts) {
            config.initial_capital = 1'000'000;
            config.commission_type = static_cast<int>(CommissionType::CASH_PER_CONTRACT);
            config.commission_value = 100'000;
        } else {
            config.initial_capital = 1'000;
        }
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_timezone("UTC");
        if (test.setup == Setup::Drawdown)
            set_pine_risk_max_drawdown(5, false);
        else
            set_pine_risk_max_intraday_loss(test.setup == Setup::Reentry ? 15'000'000 : 550'000, false);
    }

    void on_source_bar(const Bar&) override {
        for (const auto& order : orders) {
            if (order.bar != pine_bar_index()) continue;
            strategy_order(order.id, order.buy, order.units, order.limit);
            ++calls;
        }
    }

    std::string margin_call_id(std::uint64_t number) const override {
        ++margin_calls;
        return PineStrategyHost::margin_call_id(number);
    }

    std::uint64_t fills() const { return broker_fill_event_seq_; }

    const std::initializer_list<Order>& orders;
    std::size_t calls = 0;
    mutable int margin_calls = 0;
};

bool check(const Case& test) {
    Book book(test);
    const int bars = static_cast<int>(test.bars.size());
    book.run(test.bars.begin(), bars, "15", "15");
    if (book.last_run_status() || !book.last_error().empty() || book.script_bars_processed() != bars
        || book.calls != test.orders.size()) {
        std::cerr << "FAIL " << test.name << ": status " << book.last_run_status() << "/0, error '"
                  << book.last_error() << "'/'', bars " << book.script_bars_processed() << '/' << bars
                  << ", calls " << book.calls << '/' << test.orders.size() << "; trades NOT COMPARED\n";
        return false;
    }
    if (book.closed_trade_count() != test.trades.size() || book.fills() != test.fills
        || book.live_position_size() != 0 || book.margin_calls != 0) {
        std::cerr << "FAIL " << test.name << ": trades " << book.closed_trade_count() << '/'
                  << test.trades.size() << ", fills " << book.fills() << '/' << test.fills
                  << ", final units " << book.live_position_size() << "/0, margin calls "
                  << book.margin_calls << "/0; individual trades NOT COMPARED\n";
        return false;
    }
    int i = 0;
    for (const auto& want : test.trades) {
        const auto got = book.get_trade(i++);
        if (!got.is_long || got.entry_id != want.entry || got.exit_id != want.exit
            || got.qty != want.units || got.entry_bar_index != want.first || got.exit_bar_index != want.last
            || got.entry_price != want.buy || got.exit_price != want.sell) {
            std::cerr << "FAIL " << test.name << " trade " << i << ": expected long " << want.units
                      << ' ' << want.entry << " on " << want.first << '@' << want.buy << " -> "
                      << want.exit << " on " << want.last << '@' << want.sell << ", got "
                      << (got.is_long ? "long " : "short ") << got.qty << ' ' << got.entry_id
                      << " on " << got.entry_bar_index << '@' << got.entry_price << " -> "
                      << got.exit_id << " on " << got.exit_bar_index << '@' << got.exit_price << '\n';
            return false;
        }
    }
    return true;
}

constexpr auto loss = source::kIntradayLossComment;
constexpr auto drawdown = source::kMaxDrawdownComment;
constexpr Bar next_move = bar(2, 100, 105, 90, 95);
const Case cases[] = {
    // 2 * 10,000,000 > 15,000,000 while flat; the next fee leaves 70,000,000 < 90% of 80,000,000.
    {"A", Setup::Reentry,
     {flat(0, 100), flat(1, 100), flat(2, 100), bar(3, 100, 105, 90, 95), flat(96, 100), flat(97, 100)},
     {{0, "first", true, 1}, {1, "sell", false, 1}, {2, "again", true, 720'000},
      {4, "next day", true, 1}, {5, "finish", false, 1}},
     6,
     {{"first", "sell", 1, 0, 1, 100, 100}, {"again", loss, 720'000, 2, 3, 100, 100},
      {"next day", "finish", 1, 4, 5, 100, 100}}},

    // Fees of (4 + 2) * 100,000 exceed 550,000; the second sale leaves one for the next open.
    {"B1", Setup::Cuts,
     {flat(0, 100), flat(1, 100), next_move},
     {{0, "buy", true, 4}, {1, "first", false, 2}, {1, "second", false, 1}},
     4,
     {{"buy", "first", 2, 0, 1, 100, 100}, {"buy", "second", 1, 0, 1, 100, 100},
      {"buy", loss, 1, 0, 2, 100, 100}}},

    // At the high, fees reach 400,000 + 200,000 > 550,000; both limits trade before the account's turn.
    {"B2", Setup::Cuts,
     {flat(0, 100), flat(1, 90), bar(2, 90, 100, 85, 95)},
     {{0, "buy", true, 4}, {1, "first", false, 2, 100}, {1, "second", false, 1, 100}},
     4,
     {{"buy", "first", 2, 0, 2, 100, 100}, {"buy", "second", 1, 0, 2, 100, 100},
      {"buy", loss, 1, 0, 2, 100, 100}}},

    // Fees reach 400,000 + 200,000 > 550,000; without another fill the repeated open does not count.
    {"C1", Setup::Cuts,
     {flat(0, 100), flat(1, 100), next_move},
     {{0, "buy", true, 4}, {1, "first", false, 2}},
     3,
     {{"buy", "first", 2, 0, 1, 100, 100}, {"buy", loss, 2, 0, 2, 100, 105}}},

    // Fees reach 400,000 + 200,000 > 550,000; the nearer low comes first, then the high is also the close.
    {"C2", Setup::Cuts,
     {flat(0, 100), flat(1, 90), bar(2, 90, 100, 85, 100), bar(3, 100, 105, 90, 95)},
     {{0, "buy", true, 4}, {1, "first", false, 2, 100}},
     3,
     {{"buy", "first", 2, 0, 2, 100, 100}, {"buy", loss, 2, 0, 3, 100, 105}}},

    // The opening loss is 3 * (100 - 92) = 24 > 5; two sales leave one unit and the next buy is blocked.
    {"D", Setup::Drawdown,
     {flat(0, 100), flat(1, 100), bar(2, 92, 95, 85, 90), flat(3, 100)},
     {{0, "buy", true, 3}, {1, "first", false, 1}, {1, "second", false, 1}, {2, "retry", true, 1}},
     4,
     {{"buy", "first", 1, 1, 2, 100, 92}, {"buy", "second", 1, 1, 2, 100, 92},
      {"buy", drawdown, 1, 1, 2, 100, 92}}},
};
} // namespace

int main() {
    bool ok = true;
    for (const auto& test : cases) {
        try {
            if (!check(test)) ok = false;
        } catch (const std::exception& error) {
            std::cerr << "FAIL " << test.name << ": " << error.what() << "; trades NOT COMPARED\n";
            ok = false;
        }
    }
    return ok ? 0 : 1;
}
