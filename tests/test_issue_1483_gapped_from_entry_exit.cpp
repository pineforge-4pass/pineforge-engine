#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <iostream>
#include <limits>

namespace {
using namespace pineforge;

constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr double lot = 7;
constexpr double limit = 331;

class Book final : public source::PineStrategyHost {
public:
    Book() {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_string("ticker", "PAPERLOT");
        set_syminfo_mintick(1);
    }

    void on_source_bar(const Bar&) override {
        ++bars_seen;
        switch (pine_bar_index()) {
        case 0: strategy_entry("A", true, omitted, omitted, lot); break;
        case 2:
            strategy_entry("B", true, omitted, omitted, lot);
            strategy_exit("XB", "B", limit, omitted);
            break;
        case 5: strategy_close("", "Finish"); break;
        }
    }

    int bars_seen = 0;
};

struct Row {
    const char* name;
    double next_open, next_high, later_high;
    int exit_bar;  // -1 when the script closes both lots.
    double exit_price;
};

bool replay(const Row& row) {
    const std::array<Bar, 7> bars{{
        {309, 313, 307, 311, 17, 60000},
        {311, 315, 309, 313, 17, 120000},
        {313, 319, 311, 317, 17, 180000},
        {row.next_open, row.next_high, 315, 319, 17, 240000},
        {319, row.later_high, 317, 319, 17, 300000},
        {319, 323, 317, 321, 17, 360000},
        {321, 325, 319, 323, 17, 420000},
    }};
    Book book;
    book.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    if (!book.last_error().empty() || book.bars_seen != static_cast<int>(bars.size())) {
        std::cerr << row.name << " NOT COMPARED: error '" << book.last_error()
                  << "' expected ''; bars " << book.bars_seen << " expected " << bars.size() << '\n';
        return false;
    }
    if (book.report_trade_count() != 2) {
        std::cerr << row.name << " NOT COMPARED: report rows " << book.report_trade_count()
                  << " expected 2\n";
        return false;
    }
    for (int i = 0; i < 2; ++i) {
        const auto trade = book.get_report_trade(i);
        const char* entry = i == 0 ? "A" : "B";
        const int entry_bar = i == 0 ? 1 : 3;
        const bool target = i == 0 && row.exit_bar >= 0;
        const char* exit = target ? "XB" : "__pine_close_all";
        const int exit_bar = target ? row.exit_bar : 6;
        const double exit_price = target ? row.exit_price : bars.back().open;
        if (!trade.is_long || trade.open_at_end || trade.qty != lot
            || trade.entry_id != entry || trade.entry_bar_index != entry_bar
            || trade.entry_price != bars[entry_bar].open || trade.exit_id != exit
            || trade.exit_bar_index != exit_bar || trade.exit_price != exit_price) {
            std::cerr << row.name << " FAIL: " << trade.entry_id << ' ' << trade.entry_bar_index
                      << '@' << trade.entry_price << " -> " << trade.exit_id << ' '
                      << trade.exit_bar_index << '@' << trade.exit_price << " size " << trade.qty
                      << "; expected " << entry << ' ' << entry_bar << '@' << bars[entry_bar].open
                      << " -> " << exit << ' ' << exit_bar << '@' << exit_price << " size " << lot << '\n';
            return false;
        }
    }
    std::cout << row.name << " PASS\n";
    return true;
}
}  // namespace

int main() {
    const Row rows[] = {
        // Lot and fill point measured on TradingView (2026-12-10); invented prices.
        {"GAP", 337, 341, 323, 3, 337},
        // First touch inside the entry bar, measured on TradingView (2026-12-10).
        {"INSIDE", 317, 335, 323, 3, limit},
        // First touch on a later bar, measured on TradingView (2026-12-10).
        {"LATER", 317, 323, 335, 4, limit},
        // Neither lot hits the target, measured on TradingView (2026-12-10).
        {"NONE", 317, 323, 323, -1, omitted},
    };
    int failures = 0;
    for (const auto& row : rows) if (!replay(row)) ++failures;
    return failures == 0 ? 0 : 1;
}
