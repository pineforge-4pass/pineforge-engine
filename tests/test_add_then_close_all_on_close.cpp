#include "entry_amount_fixture.hpp"

#include <algorithm>
#include <iostream>
#include <string>

namespace {
using namespace entry_amount;
constexpr double first_close = 64;
constexpr double last_close = 68;

class AddThenClose final : public Host {
public:
    AddThenClose(bool buy, bool recalculate)
        : Host(Amount::Fixed, true, 2), buy_(buy) {
        fixture_configuration().calc_on_order_fills = recalculate;
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("H", buy_);
        if (last_bar != 2) return;
        held = live_position_size();
        strategy_entry("ADD", buy_);
        strategy_close_all();
    }

    double held = missing;

private:
    bool buy_;
};

void print_actual(const AddThenClose& host) {
    for (const auto& fill : host.fills)
        std::cerr << " [" << fill.id << " bar=" << fill.bar << " phase=" << int(fill.phase)
                  << " price=" << fill.price << " closed=" << fill.closed
                  << " opened=" << fill.opened << ']';
    std::cerr << " position=" << host.live_position_size() << '\n';
}

int check(bool buy, bool recalculate) {
    const std::string name = std::string(buy ? "long_" : "short_")
        + (recalculate ? "add_then_close_all_fills_on" : "add_then_close_all_fills_off");
    AddThenClose host(buy, recalculate);
    const bool done = host.completed({bar(0, 63, 65, 62, first_close), flat(1, 66),
                                      bar(2, 66, 69, 65, last_close)});
    const double side = buy ? 1 : -1;
    const auto* seed = host.only_fill("H");
    if (!done || host.last_run_status() != 0 || !seed || seed != &host.fills.front()  // Measured on TradingView (2026-12-12): H fills first.
        || seed->bar != 0 || seed->price != first_close || !seed->at_close(ClosePoint::AfterCalculation)  // Measured on TradingView (2026-12-12): H fills at bar zero's close.
        || seed->closed != 0 || seed->opened != side || host.held != side) {  // Measured on TradingView (2026-12-12): one H unit is held before the add.
        std::cerr << "NOT COMPARED " << name << ": completed=" << done << "/1 status="
                  << host.last_run_status() << "/0 error='" << host.last_error()
                  << "'/'' last bar=" << host.last_bar << "/2 held=" << host.held
                  << '/' << side << " expected H first at bar 0 close " << first_close;
        print_actual(host);
        return 2;
    }

    const auto lots = host.native_open_lots(last_close);
    if (host.fills.size() != 3 || host.closed_trade_count() != 1 || lots.size() != 1) {  // Measured on TradingView (2026-12-12): three fills leave only ADD open.
        std::cerr << "NOT COMPARED " << name << ": fills=" << host.fills.size()
                  << "/3 closed trades=" << host.closed_trade_count() << "/1 open lots="
                  << lots.size() << "/1 expected the buy first, then the sell, at bar 2 close " << last_close;
        print_actual(host);
        return 2;
    }
    const auto& close = host.fills[buy ? 2 : 1];  // Measured on TradingView (2026-12-12): the buy fills first; close_all sells second on the long side.
    const auto& add = host.fills[buy ? 1 : 2];  // Measured on TradingView (2026-12-12): the buy fills first; the add sells second on the short side.
    const auto trade = host.closed_trade(0);
    bool match = seed->ordinal < host.fills[1].ordinal && host.fills[1].ordinal < host.fills[2].ordinal;  // Measured on TradingView (2026-12-12): the buy fills before the sell at the closing print.
    match &= close.id == "__close__" && close.closed == 1 && close.opened == 0;  // Measured on TradingView (2026-12-12): close_all closes one unit.
    match &= trade.entry_id == "H" && trade.exit_id == close.id && trade.is_long == buy && trade.qty == 1;  // Measured on TradingView (2026-12-12): close_all takes H.
    match &= add.id == "ADD" && add.closed == 0 && add.opened == side;  // Measured on TradingView (2026-12-12): ADD opens one on H's side.
    for (const auto* fill : {&close, &add}) {
        match &= fill->bar == 2 && fill->price == last_close && fill->at_close(ClosePoint::AfterCalculation);  // Measured on TradingView (2026-12-12): both fill at bar two's close.
    }
    match &= lots.front().entry_label == "ADD" && host.live_position_size() == side;  // Measured on TradingView (2026-12-12): ADD holds the final unit.
    if (!match) {
        std::cerr << "FAIL " << name << ": expected the buy first, close_all of H, ADD kept, at bar 2 close "
                  << last_close << " position=" << side << "; actual " << trade.entry_id << "->"
                  << trade.exit_id << " units=" << trade.qty << " open=" << lots.front().entry_label;
        print_actual(host);
        return 1;
    }
    std::cout << "PASS " << name << '\n';
    return 0;
}
} // namespace

int main() {
    int result = 0;
    for (bool buy : {true, false})
        for (bool recalculate : {false, true})
            result = std::max(result, check(buy, recalculate));
    return result;
}
