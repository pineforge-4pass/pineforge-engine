#include "entry_amount_fixture.hpp"

#include <cmath>
#include <iostream>

namespace {
using namespace entry_amount;

struct Row {
    const char* name;
    bool is_long;
    bool with_b;
    double close_qty;
    double expected;
};

class Book final : public Host {
public:
    explicit Book(const Row& row) : Host(Amount::Fixed, false, 2, 100), row(row) {
        set_syminfo_string("tickerid", "AAA:XXX");
    }

    void on_source_bar(const Bar& bar) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("A", row.is_long, missing, missing, 2);
        if (last_bar == 1 && row.with_b) strategy_entry("B", row.is_long, missing, missing, 2);
        if (last_bar != 2) return;

        for (const auto& lot : native_open_lots(bar.close)) {
            if (lot.entry_label == "A") a += lot.signed_units;
            if (lot.entry_label == "B") b += lot.signed_units;
        }
        strategy_close("A", "", row.close_qty);
        strategy_exit("X", "A", missing, bar.close + (row.is_long ? -1 : 1));

    }

    const Row& row;
    double a = 0, b = 0;
};

bool check(const Row& row) {
    Book book(row);
    const bool done = book.completed({flat(0, 2), flat(1, 2), flat(2, 2),
                                      bar(3, 2, 3, 1, 2)});
    const double a = row.is_long ? 2 : -2;
    const double b = row.with_b ? a : 0;
    const double closing = std::isnan(row.close_qty) ? 2 : row.close_qty;
    const auto* close = book.only_fill("Close entry(s) order strategy.close_0");
    if (!done || book.a != a || book.b != b || !close || close->closed != closing) {
        std::cerr << row.name << " NOT COMPARED: completed " << done << "/1, error '"
                  << book.last_error() << "'/'', A " << book.a << '/' << a << ", B "
                  << book.b << '/' << b << ", close " << (close ? close->closed : 0) << '/' << closing << '\n';
        return false;
    }
    const int stops = row.expected > 0 ? 1 : 0;
    const auto* exit = book.only_fill("X");
    if (book.closed_trade_count() != std::size_t(1 + stops) || book.live_position_size() != b
        || bool(exit) != bool(stops) || (exit && (exit->closed != row.expected || exit->opened
            || exit->price != (row.is_long ? 1 : 3) || exit->ordinal <= close->ordinal))) {
        std::cerr << row.name << " FAIL: stops " << bool(exit) << '/' << stops
                  << ", closed " << (exit ? exit->closed : 0) << '/' << row.expected << '\n';
        return false;
    }
    return true;
}
} // namespace

int main() {
    const Row rows[] = {
        // Derived, not measured: a close takes its entry's own lots first; no TradingView reading covers this.
        {"long partial", true, true, 1, 1},
        // Derived, not measured: a close takes its entry's own lots first; no TradingView reading covers this.
        {"long full", true, true, missing, 0},
        // Derived, not measured: a close takes its entry's own lots first; no TradingView reading covers this.
        {"short partial", false, true, 1, 1},
        // Derived, not measured: a close takes its entry's own lots first; no TradingView reading covers this.
        {"short full", false, true, missing, 0},
        {"single entry", true, false, 1, 1},
    };
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}
