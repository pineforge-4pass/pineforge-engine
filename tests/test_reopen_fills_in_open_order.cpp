// A close of the whole position, an entry on the side it held and an entry on
// the other side, all sent by one calculation. They fill together at the next
// open: buys before sells, then in the order of their calls.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1704067200000LL;
constexpr std::int64_t quarter_hour = 900000;

struct Program {
    const char* name;
    bool held_long;
    bool close_all;
    int cap;
    const char* held;
    const char* reopen;
    const char* turn;
    double held_units;
    double reopen_units;
    double turn_units;
    double next_open;
    // Percent of equity for all three entries; zero sends the units above.
    double percent;
    // Two recordings end with a call that finds nothing to do.
    const char* idle_close = nullptr;
    const char* idle_cancel = nullptr;
};

class Book final : public source::PineStrategyHost {
public:
    explicit Book(const Program& p) : p(p) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.pyramiding = p.cap;
        if (p.percent > 0.0) {
            config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
            config.default_qty_value = p.percent;
        }
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 1.0);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        const auto units = [&](double own) { return p.percent > 0.0 ? omitted : own; };
        switch (pine_bar_index()) {
        case 0:
            strategy_entry(p.held, p.held_long, omitted, omitted, units(p.held_units));
            break;
        case 2:
            before = live_position_size();
            if (p.close_all) strategy_close_all();
            else strategy_close(p.held);
            strategy_entry(p.reopen, p.held_long, omitted, omitted, units(p.reopen_units));
            strategy_entry(p.turn, !p.held_long, omitted, omitted, units(p.turn_units));
            if (p.idle_close) strategy_close(p.idle_close);
            if (p.idle_cancel) strategy_cancel(p.idle_cancel);
            break;
        case 3:
            after = live_position_size();
            strategy_close_all();
            break;
        }
    }

    const Program& p;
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
    const double open = p.next_open;
    const Bar bars[] = {
        {100, 101, 99, 100, 1000, start},
        {100, 101, 99, 100, 1000, start + quarter_hour},
        {100, 101, 99, 100, 1000, start + 2 * quarter_hour},
        {open, open + 1, open - 1, open, 1000, start + 3 * quarter_hour},
        {open, open + 1, open - 1, open, 1000, start + 4 * quarter_hour},
    };
    Book book(p);
    book.run(bars, 5, "15", "15", false);
    const double side = p.held_long ? 1.0 : -1.0;
    if (!book.last_error().empty() || book.before != side * p.held_units) {
        std::cerr << "NOT COMPARED " << p.name << ": expected to hold " << side * p.held_units
                  << ", got " << book.before << ", error '" << book.last_error() << "'\n";
        return 2;
    }

    const std::string where = std::string(p.name) + ": ";
    const std::string close = p.close_all ? "__close__" : "__close__" + std::string(p.held);
    // The close and the turn are on one side of the market, the reopen on the other.
    const std::vector<std::string> wanted_fills = p.held_long
        ? std::vector<std::string>{p.reopen, close, p.turn}
        : std::vector<std::string>{close, p.turn, p.reopen};
    std::vector<std::string> fills;
    for (const auto& event : book.native_events(0)) {
        if (!event.command) continue;
        const auto* fill = std::get_if<native_order::ExecutionAppliedEvent>(&*event.command);
        if (fill && fill->interval_open_ms() == bars[3].timestamp) fills.push_back(fill->request().label);
    }
    bool ok = same(where + "fills at the open", fills.size(), wanted_fills.size());
    for (std::size_t i = 0; i < fills.size() && i < wanted_fills.size(); ++i)
        ok &= same(where + "fill " + std::to_string(i + 1), fills[i], wanted_fills[i]);
    ok &= same(where + "position after the open", book.after, -side * p.turn_units);

    struct Trade {
        std::string entry, exit;
        bool is_long;
        double units, entry_price;
    };
    // The order that fills later closes the lot the earlier one opened.
    const std::vector<Trade> trades{
        {p.held, close, p.held_long, p.held_units, 100},
        p.held_long ? Trade{p.reopen, p.turn, true, p.reopen_units, open}
                    : Trade{p.turn, p.reopen, true, p.reopen_units, open},
        {p.turn, "__close__", !p.held_long, p.turn_units, open},
    };
    ok &= same(where + "closed trades", book.trade_count(), static_cast<int>(trades.size()));
    for (int i = 0; i < book.trade_count() && i < static_cast<int>(trades.size()); ++i) {
        const auto got = book.get_trade(i);
        const auto& want = trades[static_cast<std::size_t>(i)];
        const auto at = where + "trade " + std::to_string(i + 1) + " ";
        ok &= same(at + "entry", got.entry_id, want.entry);
        ok &= same(at + "exit", got.exit_id, want.exit);
        ok &= same(at + "long", got.is_long, want.is_long);
        ok &= same(at + "units", got.qty, want.units);
        ok &= same(at + "entry price", got.entry_price, want.entry_price);
        ok &= same(at + "exit price", got.exit_price, open);
    }
    std::cout << (ok ? "PASS " : "FAIL ") << p.name << '\n';
    return ok ? 0 : 1;
}
} // namespace

int main() {
    const Program programs[] = {
        // Recorded on TradingView (2026-12-12 and 2026-12-13): the calls, the
        // units and the trades. With a short position the trades also show that
        // the turn fills before the reopen. With a long one they come out alike
        // in either order, so there the order of the fills is derived.
        {"short closed by id, reopened under its id", false, false, 3, "C", "C", "D", 2, 2, 2, 100, 0},
        {"short closed by id, smaller reopen", false, false, 1, "B", "B", "A", 4, 1, 2, 100, 0},
        {"short closed whole", false, true, 1, "B", "B", "A", 2, 3, 3, 100, 0},
        {"short closed whole, smaller reopen", false, true, 1, "B", "B", "A", 4, 1, 3, 100, 0},
        {"long closed by id, reopened under its id", true, false, 1, "B", "B", "A", 2, 2, 1, 100, 0, "D"},
        {"long closed whole", true, true, 1, "C", "B", "A", 2, 2, 2, 100, 0, nullptr, "D"},
        // Derived, not measured: ten percent of 10000 at the calling close of
        // 100 is ten units, and the gap to the next open doesn't change them.
        {"short closed by id, percent size", false, false, 1, "B", "B", "A", 10, 10, 10, 110, 10},
        {"long closed by id, percent size", true, false, 1, "B", "B", "A", 10, 10, 10, 90, 10},
        {"short closed whole, percent size", false, true, 1, "B", "B", "A", 10, 10, 10, 110, 10},
        {"long closed whole, percent size", true, true, 1, "B", "B", "A", 10, 10, 10, 90, 10},
    };
    int status = 0;
    for (const auto& p : programs) {
        const int rc = run(p);
        if (rc > status) status = rc;
    }
    return status;
}
