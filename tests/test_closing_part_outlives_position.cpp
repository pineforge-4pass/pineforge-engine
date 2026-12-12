// An entry on the other side whose own size the account can't pay at the call
// sends only its closing part. From then on that part is an ordinary order with
// the units of its call: when another order has taken the position first, it
// opens those units at its level, and nothing asks for the money again.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1704067200000LL;
constexpr std::int64_t quarter_hour = 900000;
constexpr int bars_run = 6;
constexpr int call_bar = 1;

// What the calculation that sends the turn also calls.
enum class Beside { Nothing, CloseAllAfter, CloseAllBefore, ClosePartAfter, CloseAllNextBar };

struct Program {
    const char* name;
    bool held_long;
    double held;
    // The turn: its own size and its level. Without a level it's a market order.
    double own, limit, stop;
    int reached;
    Beside beside;
    double close_takes, turn_closes, turn_opens;
    // The lot the turn opens can lack money: margin calls follow its fill.
    bool calls_follow = false;
};

struct Fill {
    std::string id;
    int bar;
    double price, closed, opened;
};

class Book final : public source::PineStrategyHost {
public:
    explicit Book(const Program& p) : p(p) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.margin_long = config.margin_short = 100;
        config.pyramiding = 4;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) strategy_entry("held", p.held_long, omitted, omitted, p.held);
        if (bar == call_bar) {
            before = live_position_size();
            if (p.beside == Beside::CloseAllBefore) strategy_close_all();
            strategy_entry("turn", !p.held_long, p.limit, p.stop, p.own);
            if (p.beside == Beside::CloseAllAfter) strategy_close_all();
            if (p.beside == Beside::ClosePartAfter) strategy_close("held", "", omitted, 40);
        }
        if (bar == call_bar + 1 && p.beside == Beside::CloseAllNextBar) strategy_close_all();
        if (bar == bars_run - 1) after = live_position_size();
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back({fill.request().label, fill.interval_index(), fill.resolved_price,
                         fill.closed_units, fill.opened_units});
    }

    const Program& p;
    std::vector<Fill> fills;
    double before = omitted;
    double after = omitted;
};

template<class Actual, class Expected>
bool same(const std::string& where, const Actual& actual, const Expected& expected) {
    if (actual == expected) return true;
    std::cerr << "FAIL " << where << ": expected " << expected << ", got " << actual << '\n';
    return false;
}

int run(const Program& p) {
    const bool priced = std::isfinite(p.limit) || std::isfinite(p.stop);
    const double level = std::isfinite(p.limit) ? p.limit : priced ? p.stop : 100.0;
    std::vector<Bar> bars;
    for (int i = 0; i < bars_run; ++i) {
        const bool reaches = priced && i == p.reached;
        bars.push_back({100, reaches ? std::max(101.0, level + 1) : 101.0,
                        reaches ? std::min(99.0, level - 1) : 99.0, 100, 1000,
                        start + i * quarter_hour});
    }
    Book book(p);
    book.run(bars.data(), bars_run, "15", "15", false);
    const double side = p.held_long ? 1.0 : -1.0;
    if (!book.last_error().empty() || book.before != side * p.held) {
        std::cerr << "NOT COMPARED " << p.name << ": expected to hold " << side * p.held
                  << ", got " << book.before << ", error '" << book.last_error() << "'\n";
        return 2;
    }

    std::vector<Fill> wanted{{"held", 1, 100, 0, side * p.held}};
    if (p.close_takes > 0.0) {
        const bool part = p.beside == Beside::ClosePartAfter;
        const int bar = call_bar + (p.beside == Beside::CloseAllNextBar ? 2 : 1);
        wanted.push_back({part ? "__close__held" : "__close__", bar, 100, p.close_takes, 0});
    }
    if (p.turn_closes > 0.0 || p.turn_opens > 0.0)
        wanted.push_back({"turn", p.reached, level, p.turn_closes, -side * p.turn_opens});

    const std::string where = std::string(p.name) + ": ";
    bool ok = p.calls_follow
        ? same(where + "enough fills", book.fills.size() >= wanted.size(), true)
        : same(where + "fills", book.fills.size(), wanted.size());
    for (std::size_t i = 0; i < wanted.size() && i < book.fills.size(); ++i) {
        const auto at = where + "fill " + std::to_string(i + 1) + " ";
        ok &= same(at + "order", book.fills[i].id, wanted[i].id);
        ok &= same(at + "bar", book.fills[i].bar, wanted[i].bar);
        ok &= same(at + "price", book.fills[i].price, wanted[i].price);
        ok &= same(at + "closed", book.fills[i].closed, wanted[i].closed);
        ok &= same(at + "opened", book.fills[i].opened, wanted[i].opened);
    }
    if (!p.calls_follow)
        ok &= same(where + "end position", book.after,
                   side * (p.held - p.close_takes - p.turn_closes - p.turn_opens));
    std::cout << (ok ? "PASS " : "FAIL ") << p.name << '\n';
    return ok ? 0 : 1;
}
} // namespace

int main() {
    // Each program's calls and what its orders trade are recorded on TradingView
    // (2026-12-13), with a long and with a short position. Prices and sizes here
    // are made up: 900 units cost over eight times the equity, 20 can be paid.
    using B = Beside;
    const double none = omitted;
    const Program programs[] = {
        {"long, stop alone", true, 10, 900, none, 95, 3, B::Nothing, 0, 10, 0},
        {"short, stop alone", false, 10, 900, none, 105, 3, B::Nothing, 0, 10, 0},
        {"long, stop then close_all", true, 10, 900, none, 95, 3, B::CloseAllAfter, 10, 0, 10},
        {"short, stop then close_all", false, 10, 900, none, 105, 3, B::CloseAllAfter, 10, 0, 10},
        {"long, stop then close_all, level on the next bar", true, 10, 900, none, 95, 2,
         B::CloseAllAfter, 10, 0, 10},
        {"short, stop then close_all, level on the next bar", false, 10, 900, none, 105, 2,
         B::CloseAllAfter, 10, 0, 10},
        {"long, limit then close_all", true, 10, 900, 105, none, 3, B::CloseAllAfter, 10, 0, 10},
        {"short, limit then close_all", false, 10, 900, 95, none, 3, B::CloseAllAfter, 10, 0, 10},
        {"long, stop then close of 40 percent", true, 10, 900, none, 95, 3,
         B::ClosePartAfter, 4, 6, 4},
        {"short, stop then close of 40 percent", false, 10, 900, none, 105, 3,
         B::ClosePartAfter, 4, 6, 4},
        {"long, limit then close of 40 percent", true, 10, 900, 105, none, 3,
         B::ClosePartAfter, 4, 6, 4},
        {"short, limit then close of 40 percent", false, 10, 900, 95, none, 3,
         B::ClosePartAfter, 4, 6, 4},
        {"long, stop, close_all one bar later", true, 10, 900, none, 95, 4,
         B::CloseAllNextBar, 10, 0, 10},
        {"short, stop, close_all one bar later", false, 10, 900, none, 105, 4,
         B::CloseAllNextBar, 10, 0, 10},
        // The planned position is flat already, so there is nothing to close and
        // the whole turn is refused.
        {"long, close_all then stop", true, 10, 900, none, 95, 3, B::CloseAllBefore, 10, 0, 0},
        {"short, close_all then stop", false, 10, 900, none, 105, 3, B::CloseAllBefore, 10, 0, 0},
        // At market the turn takes the position itself and close_all finds nothing.
        {"long, market then close_all", true, 10, 900, none, none, 2, B::CloseAllAfter, 0, 10, 0},
        {"short, market then close_all", false, 10, 900, none, none, 2, B::CloseAllAfter, 0, 10, 0},
        // Its own 20 units can be paid: it keeps them and the 10 it was to close.
        {"long, payable stop then close_all", true, 10, 20, none, 95, 3,
         B::CloseAllAfter, 10, 0, 30},
        {"short, payable stop then close_all", false, 10, 20, none, 105, 3,
         B::CloseAllAfter, 10, 0, 30},
        // 99 units at 105 cost more than the whole 10000, and still they open.
        {"long, limit that opens for more than the equity", true, 99, 900, 105, none, 3,
         B::CloseAllAfter, 99, 0, 99, true},
    };
    int status = 0;
    for (const auto& p : programs) {
        const int rc = run(p);
        if (rc > status) status = rc;
    }
    return status;
}
