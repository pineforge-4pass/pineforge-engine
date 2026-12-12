#include "entry_amount_fixture.hpp"

#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace entry_amount;
constexpr double price = 64;
constexpr double tick = 1;

enum class Kind { Stop, Limit };
enum class Calls { ExitEntry, EntryExit, ExitClose, CloseExit };

// All fills after H trade against H's original side. Keep the two parts
// separate: opening eight at once differs from opening five and adding three.
struct ExpectedFill {
    const char* id;
    double closed, opened;
};

struct Shape {
    const char* name;
    Kind kind;
    Calls calls;
    std::vector<ExpectedFill> fills;
    double opposite_units;
};

const Shape shapes[] = {
    {"stop_exit_then_entry", Kind::Stop, Calls::ExitEntry,
     {{"X", 3, 0}, {"R", 0, 8}}, 8},  // Measured on TradingView (2026-12-12): X closes H, then R opens eight.
    {"limit_exit_then_entry", Kind::Limit, Calls::ExitEntry,
     {{"X", 3, 0}, {"R", 0, 8}}, 8},  // Measured on TradingView (2026-12-12): X closes H, then R opens eight.
    {"stop_entry_then_exit", Kind::Stop, Calls::EntryExit,
     {{"R", 3, 5}, {"X", 0, 3}}, 8},  // Measured on TradingView (2026-12-12): R turns, then X adds three.
    {"limit_entry_then_exit", Kind::Limit, Calls::EntryExit,
     {{"R", 3, 5}}, 5},  // Measured on TradingView (2026-12-12): R turns and X does not fill.
    {"stop_exit_then_close", Kind::Stop, Calls::ExitClose,
     {{"__close__H", 3, 0}}, 0},  // Measured on TradingView (2026-12-12): only the close fills.
    {"stop_close_then_exit", Kind::Stop, Calls::CloseExit,
     {{"__close__H", 3, 0}}, 0},  // Measured on TradingView (2026-12-12): only the close fills.
    {"limit_exit_then_close", Kind::Limit, Calls::ExitClose,
     {{"__close__H", 3, 0}}, 0},  // Measured on TradingView (2026-12-12): only the close fills.
    {"limit_close_then_exit", Kind::Limit, Calls::CloseExit,
     {{"__close__H", 3, 0}}, 0},  // Measured on TradingView (2026-12-12): only the close fills.
};

class Orders final : public Host {
public:
    Orders(const Shape& shape, bool held_long, double level)
        : Host(Amount::Fixed), shape_(shape), held_long_(held_long), level_(level) {
        set_syminfo_mintick(tick);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0) strategy_entry("H", held_long_, missing, missing, 3);
        if (last_bar == 2) at_bar_two = live_position_size();
        if (last_bar != 1) return;
        held = live_position_size();
        const double limit = shape_.kind == Kind::Limit ? level_ : missing;
        const double stop = shape_.kind == Kind::Stop ? level_ : missing;
        if (shape_.calls == Calls::EntryExit) strategy_entry("R", !held_long_, limit, stop, 5);
        if (shape_.calls == Calls::CloseExit) strategy_close("H");
        strategy_exit("X", "H", limit, stop);
        if (shape_.calls == Calls::ExitEntry) strategy_entry("R", !held_long_, limit, stop, 5);
        if (shape_.calls == Calls::ExitClose) strategy_close("H");
    }

    double held = missing;
    double at_bar_two = missing;

private:
    const Shape& shape_;
    bool held_long_;
    double level_;
};

void print_actual(const Orders& orders) {
    std::cerr << " actual fills=" << orders.fills.size();
    for (const auto& fill : orders.fills)
        std::cerr << " [" << fill.id << " bar=" << fill.bar << " phase=" << int(fill.phase)
                  << " closed=" << fill.closed << " opened=" << fill.opened
                  << " price=" << fill.price << ']';
    std::cerr << " position=" << orders.at_bar_two << '\n';
}

int check(const Shape& shape, bool held_long, bool open_past) {
    const std::string name = std::string(held_long ? "long_" : "short_") + shape.name
        + (open_past ? "_open_past" : "_inside");
    const bool above = held_long == (shape.kind == Kind::Limit);
    const double step = above ? tick : -tick;
    const double level = price + step;
    const double open = open_past ? level + step : price;
    const double extreme = open_past ? open : level;
    Orders orders(shape, held_long, level);
    const bool done = orders.completed({flat(0, price), flat(1, price),
        bar(2, open, std::max(open, extreme), std::min(open, extreme), open), flat(3, open)});
    const double side = held_long ? 1 : -1;
    const auto* seed = orders.only_fill("H");
    if (!done || orders.last_run_status() != 0 || !seed || seed != &orders.fills.front()  // Measured on TradingView (2026-12-12): H fills first.
        || seed->bar != 1 || seed->phase != NativePathPhase::Open || seed->price != price  // Measured on TradingView (2026-12-12): H fills at the next open.
        || seed->closed != 0 || seed->opened != side * 3 || orders.held != side * 3) {  // Measured on TradingView (2026-12-12): H holds three.
        std::cerr << "NOT COMPARED " << name << ": completed=" << done << "/1 status="
                  << orders.last_run_status() << "/0 error='" << orders.last_error()
                  << "'/'' last bar=" << orders.last_bar << "/3 held=" << orders.held
                  << '/' << side * 3 << " expected H first at bar 1 open " << price;
        print_actual(orders);
        return 2;
    }

    const bool at_open = open_past || shape.calls == Calls::ExitClose || shape.calls == Calls::CloseExit;
    const double expected_price = at_open ? open : level;  // Measured on TradingView (2026-12-12): the close uses the open; inside fills use the level.
    const auto phase = at_open ? NativePathPhase::Open : (above ? NativePathPhase::High : NativePathPhase::Low);
    const double position = -side * shape.opposite_units;  // Measured on TradingView (2026-12-12): flat or on the other side.
    const auto count = 1 + shape.fills.size();
    bool match = orders.at_bar_two == position;  // Measured on TradingView (2026-12-12): the position is set by the end of bar two.
    if (orders.fills.size() != count || orders.closed_trade_count() != 1) {  // Measured on TradingView (2026-12-12): only H closes and there are no extra fills.
        std::cerr << "NOT COMPARED " << name << ": fill sequence lengths " << orders.fills.size()
                  << '/' << count << ", closed trades " << orders.closed_trade_count() << "/1\n";
        match = false;
    } else {
        const auto trade = orders.closed_trade(0);
        match &= trade.entry_id == "H" && trade.is_long == held_long && trade.qty == 3;  // Measured on TradingView (2026-12-12): the sale or purchase closes H in full.
        for (std::size_t i = 0; i < shape.fills.size(); ++i) {
            const auto& got = orders.fills[i + 1];
            const auto& want = shape.fills[i];
            match &= got.ordinal > orders.fills[i].ordinal && got.id == want.id;  // Measured on TradingView (2026-12-12): the fills follow the stated order.
            match &= got.closed == want.closed && got.opened == -side * want.opened;  // Measured on TradingView (2026-12-12): each fill trades against H's original side.
            match &= got.bar == 2 && got.phase == phase && got.price == expected_price;  // Measured on TradingView (2026-12-12): fills share the open or the inside touch.
        }
    }
    if (!match) {
        std::cerr << "FAIL " << name << ": expected after H at bar 2 phase=" << int(phase)
                  << " price=" << expected_price;
        for (const auto& want : shape.fills)
            std::cerr << " [" << want.id << " closed=" << want.closed
                      << " opened=" << -side * want.opened << ']';
        std::cerr << " position=" << position;
        print_actual(orders);
        return 1;
    }
    std::cout << "PASS " << name << '\n';
    return 0;
}
} // namespace

int main() {
    int result = 0;
    for (const auto& shape : shapes)
        for (bool held_long : {true, false})
            for (bool open_past : {false, true})
                result = std::max(result, check(shape, held_long, open_past));
    return result;
}
