#include "entry_amount_fixture.hpp"

#include <iostream>

namespace {
using namespace entry_amount;
constexpr int rounds = 8;

class Book : public Host {
public:
    Book() : Host(Amount::Fixed) {}

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar % 3 == 0) {
            if (last_bar) {
                samples.push_back(pending_order_count());
                // A late withdrawal cannot bring back a settled bracket.
                const auto old = "stop" + std::to_string(last_bar - 2);
                strategy_exit_cancel_bracket(old, "S");
                strategy_exit_cancel_bracket(old, "S");
                if (pending_order_count() == 0) ++cleared;
            }
            if (last_bar == 3 * rounds) strategy_close_all();
            else strategy_entry("S", false, missing, missing, 3);
        }
        if (last_bar % 3 == 2 && live_position_size() == 3 && pending_order_count() == 0)
            ++settled;
        if (last_bar % 3 != 1 || last_bar > 3 * rounds) return;

        // All prices and sizes are derived. From -3 the first buy orders 5;
        // repeating it orders 2, correcting the book from +2 to -1.
        strategy_entry("B", true, missing, missing, 2);
        strategy_entry("B", true, missing, missing, 2);
        const auto id = "stop" + std::to_string(last_bar);
        strategy_exit(id, "S", missing, 110, missing, missing, missing, 100, {}, 1);
        if (pending_order_count() == 2) ++queued;

        // The new buy orders 1 + 5. Its correction of 6 - 2 crosses flat.
        strategy_entry("B", true, missing, missing, 5);
    }

    std::vector<int> samples;
    int queued = 0, settled = 0, cleared = 0;
};

bool check_trades(const Book& book) {
    if (book.trade_count() != 2 * rounds) {
        std::cerr << "FAIL trades NOT COMPARED: rows " << book.trade_count() << '/' << 2 * rounds << '\n';
        return false;
    }
    for (int i = 0; i < 2 * rounds; ++i) {
        const auto t = book.get_trade(i);
        const bool buy = i % 2 != 0;
        const int start = 3 * (i / 2) + (buy ? 2 : 1);
        const int end = start + (buy ? 2 : 1);
        const char* from = buy ? "B" : "S";
        // strategy.close_all closed the last buy.
        const char* to = !buy ? "B" : i == 2 * rounds - 1 ? "Close position order" : "S";
        if (t.entry_id == from && t.exit_id == to && t.is_long == buy && t.qty == 3
            && t.entry_bar_index == start && t.exit_bar_index == end
            && t.entry_price == 100 && t.exit_price == 100 && t.pnl == 0
            && !t.exit_from_bracket && !t.open_at_end) continue;
        std::cerr << "FAIL trade " << i << ": expected " << from << " -> " << to
                  << " bars " << start << '/' << end << " qty 3 at 100/100, got "
                  << t.entry_id << " -> " << t.exit_id << " bars " << t.entry_bar_index
                  << '/' << t.exit_bar_index << " qty " << t.qty << " at " << t.entry_price
                  << '/' << t.exit_price << " pnl " << t.pnl << " bracket " << t.exit_from_bracket
                  << " open " << t.open_at_end << '\n';
        return false;
    }
    std::cout << "PASS trades: " << 2 * rounds << " closed rows\n";
    return true;
}
} // namespace

int main() {
    Book book;
    std::vector<Bar> bars;
    for (int i = 0; i <= 3 * rounds + 1; ++i) {
        // Cross the stale stop only after the reversal's opening fill.
        bars.push_back(i % 3 == 2 ? bar(i, 100, 111, 100, 100) : flat(i, 100));
    }
    if (!book.completed(bars) || book.samples.size() != rounds || book.queued != rounds
        || book.settled != rounds || book.live_position_size() != 0) {
        std::cerr << "NOT COMPARED: last bar " << book.last_bar << '/' << bars.size() - 1
                  << " error '" << book.last_error() << "'/'' rounds " << book.samples.size()
                  << '/' << rounds << " queued " << book.queued << '/' << rounds << " settled "
                  << book.settled << '/' << rounds << " position " << book.live_position_size() << "/0\n";
        return 2;
    }
    bool ok = check_trades(book);
    for (int i = 0; i < rounds; ++i) {
        if (book.samples[i] != 0) {
            std::cerr << "FAIL round " << i + 1 << ": pending " << book.samples[i] << "/0\n";
            ok = false;
        }
    }
    if (book.cleared != rounds) {
        std::cerr << "FAIL empty books after late withdrawal " << book.cleared << '/' << rounds << '\n';
        ok = false;
    }
    return ok ? 0 : 1;
}
