#include "entry_amount_fixture.hpp"

#include <cstddef>
#include <iostream>
#include <vector>

namespace {
using namespace entry_amount;

class Book final : public Host {
public:
    explicit Book(bool held_long) : Host(Amount::Fixed, false, 2, 100), held_long_(held_long) {
        auto config = fixture_configuration();
        config.calc_on_order_fills = false;
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar& bar) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("B", held_long_, missing, missing, 2);
        if (last_bar == 2) {
            held = live_position_size();
            const double step = held_long_ ? 1 : -1;
            const double limit = bar.close + step;
            const double stop = bar.close + 2 * step;
            strategy_cancel("B");
            strategy_cancel("B");
            strategy_entry("B", held_long_, limit, missing, 2);
            strategy_entry("C", held_long_, limit, missing, 2);
            strategy_entry("A", !held_long_, missing, stop, 3);
            strategy_entry("B", held_long_, limit, missing, 2);
        }
        if (last_bar == 3) {
            position = live_position_size();
            after = native_open_lots(bar.close);
            strategy_close_all();
        }
    }

    double held = missing;
    double position = missing;
    std::vector<pineforge::NativeOpenLot> after;

private:
    const bool held_long_;
};

bool check(bool held_long) {
    Book book(held_long);
    const char* name = held_long ? "held long" : "held short";
    const double side = held_long ? 1 : -1;
    const bool done = book.completed({flat(0, 100), flat(1, 100), flat(2, 100),
                                      flat(3, 100), flat(4, 100)});
    if (!done || book.held != 2 * side || book.fills.size() != 5
        || book.after.size() != 1 || book.closed_trade_count() != 4) {
        std::cerr << "NOT COMPARED " << name << ": completed " << done << "/1, error '"
                  << book.last_error() << "'/'', last bar " << book.last_bar << "/4, held "
                  << book.held << '/' << 2 * side << ", fills " << book.fills.size()
                  << "/5, lots after open " << book.after.size() << "/1, closed trades "
                  << book.closed_trade_count() << "/4\n";
        return false;
    }

    bool ok = true;
    const auto fill = [&](std::size_t i, int bar, const char* id, double closed, double opened) {
        const auto& f = book.fills[i];
        if (f.bar == bar && f.phase == NativePathPhase::Open && f.id == id
            && f.closed == closed && f.opened == opened) return;
        std::cerr << "FAIL " << name << " fill " << i << ": expected " << id << " at open "
                  << bar << " closed " << closed << " opened " << opened << ", got " << f.id
                  << " at bar " << f.bar << " open=" << (f.phase == NativePathPhase::Open)
                  << " closed " << f.closed << " opened " << f.opened << '\n';
        ok = false;
    };
    fill(0, 1, "B", 0, 2 * side);
    fill(1, 3, "A", 2, -3 * side);
    fill(2, 3, "B", 2, 0);
    fill(3, 3, "C", 1, side);
    fill(4, 4, "__close__", 1, 0);

    // Either limit order leaves the same net position if it fills last.
    const auto& lot = book.after.front();
    if (book.position != side || lot.entry_label != "C" || lot.signed_units != side
        || book.live_position_size() != 0) {
        std::cerr << "FAIL " << name << ": expected position " << side << " under C then flat, got "
                  << book.position << " under " << lot.entry_label << '=' << lot.signed_units
                  << " then " << book.live_position_size() << '\n';
        ok = false;
    }

    const auto trade = [&](std::size_t i, const char* entry, const char* exit,
                           bool is_long, double units) {
        const auto t = book.closed_trade(i);
        if (t.entry_id == entry && t.exit_id == exit && t.is_long == is_long && t.qty == units)
            return;
        std::cerr << "FAIL " << name << " trade " << i << ": expected " << entry << " -> "
                  << exit << " long=" << is_long << " units=" << units << ", got "
                  << t.entry_id << " -> " << t.exit_id << " long=" << t.is_long
                  << " units=" << t.qty << '\n';
        ok = false;
    };
    trade(0, "B", "A", held_long, 2);
    trade(1, "A", "B", !held_long, 2);
    trade(2, "A", "C", !held_long, 1);
    trade(3, "C", "__close__", held_long, 1);
    return ok;
}
} // namespace

int main() {
    // Recorded on TradingView, a script that makes exactly these calls.
    bool ok = check(true);
    // Derived, not measured: the mirror of the recorded case.
    ok &= check(false);
    return ok ? 0 : 1;
}
