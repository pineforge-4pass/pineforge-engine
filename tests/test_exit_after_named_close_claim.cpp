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

        // Read the reservation now, before a fill can cap it to the remaining lot.
        for (const auto& pending : adapter_.fixture_pending_snapshots()) {
            const auto& order = pending.snapshot;
            if (order.family == source::PineOrderFamily::Close && order.source_id == "A")
                closing += order.projection_remaining_qty;
            if (order.source_id == "X" && order.from_entry == "A") {
                ++stops;
                reserved += order.projection_remaining_qty;
            }
        }
    }

    const Row& row;
    double a = 0, b = 0, closing = 0, reserved = 0;
    int stops = 0;
};

bool check(const Row& row) {
    Book book(row);
    const bool done = book.completed({flat(0, 2), flat(1, 2), flat(2, 2)});
    const double a = row.is_long ? 2 : -2;
    const double b = row.with_b ? a : 0;
    const double closing = std::isnan(row.close_qty) ? 2 : row.close_qty;
    if (!done || book.a != a || book.b != b || book.closing != closing) {
        std::cerr << row.name << " NOT COMPARED: completed " << done << "/1, error '"
                  << book.last_error() << "'/'', A " << book.a << '/' << a << ", B "
                  << book.b << '/' << b << ", close " << book.closing << '/' << closing << '\n';
        return false;
    }
    const int stops = row.expected > 0 ? 1 : 0;
    if (book.stops != stops || book.reserved != row.expected) {
        std::cerr << row.name << " FAIL: stops " << book.stops << '/' << stops
                  << ", reserved " << book.reserved << '/' << row.expected << '\n';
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
