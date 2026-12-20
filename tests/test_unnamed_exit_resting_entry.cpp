#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>

namespace {
using namespace pineforge;

constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr double tick = 0.5;

// Prices for a buy, reflected about the initial close for a sell. The
// opening gap separates the fill from the order price for both parents.
struct Entry {
    double limit, stop, fill;
};
constexpr Entry bid{96, na, 94};
constexpr Entry breakout{na, 104, 106};

struct Row {
    const char* name;
    Entry entry;
    double target, stop, profit_ticks, loss_ticks;
    double expected_exit;
    int first_call = 1, last_call = 1;
    double target_step = 0;
    const char* from_entry = "";
    int entry_bar = 0;
};

// Derived from the standing exit rule. Bar 3 opens the trade and then
// crosses the exit. A child first placed at that bar's close is too late.
constexpr Row rows[] = {
    {"R1.price-stop", bid, na, 90, na, na, 90},
    {"R2.tick-stop", bid, na, na, na, 8, bid.fill - 8 * tick},
    {"R3.price-target", bid, 98, na, na, na, 98},
    {"R4.price-stop", breakout, na, 102, na, na, 102},
    {"R4.tick-stop", breakout, na, na, na, 8, breakout.fill - 8 * tick},
    {"R4.price-target", breakout, 110, na, na, na, 110},
    {"R5.with-entry", bid, na, 90, na, na, 90, 0, 0},
    // Targets 96, 98, 100. Only the last call stands; its tick target
    // comes first at 99, which neither earlier definition would give.
    {"R6.reissued", bid, 96, na, 10, na, bid.fill + 10 * tick, 0, 2, 2},
    {"R7.named", bid, na, 90, na, na, 90, 1, 1, 0, "E"},
    // No order works at the call. The later entry must remain open.
    {"R8.before-entry", bid, na, 90, na, na, na, 1, 1, 0, "", 2},
};

class Book final : public source::PineStrategyHost {
public:
    Book(const Row& row, bool buy) : row_(row), buy_(buy) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_timezone("Etc/UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(tick);
    }

    double price(double level) const { return buy_ ? level : 200 - level; }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == row_.entry_bar)
            strategy_entry("E", buy_, price(row_.entry.limit), price(row_.entry.stop), 2);
        if (i >= row_.first_call && i <= row_.last_call)
            strategy_exit("X", row_.from_entry, price(row_.target + i * row_.target_step),
                          price(row_.stop), na, na, na, 100, "", na, "",
                          row_.profit_ticks, row_.loss_ticks);
    }

private:
    const Row& row_;
    bool buy_;
};

bool check(const Row& row, bool buy) {
    Book book(row, buy);
    const char* side = buy ? "long" : "short";
    const double fill = book.price(row.entry.fill);
    const Bar bars[] = {
        {100, 101, 99, 100, 10, 60'000},
        {100, 101, 99, 100, 10, 120'000},
        {100, 101, 99, 100, 10, 180'000},
        {fill, fill + 7, fill - 7, fill, 10, 240'000},
        {fill, fill + 1, fill - 1, fill, 10, 300'000},
    };
    book.run(bars, 5, "1", "1");
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.script_bars_processed() != 5 || book.report_trade_count() != 1) {
        std::fprintf(stderr, "%s.%s NOT COMPARED: status %d/0 error '%s'/'' "
                     "bars %lld/5 report rows %d/1\n", row.name, side,
                     book.last_run_status(), book.last_error().c_str(),
                     static_cast<long long>(book.script_bars_processed()), book.report_trade_count());
        return false;
    }
    const auto trade = book.get_report_trade(0);
    if (trade.entry_id != "E" || trade.is_long != buy || trade.qty != 2
        || trade.entry_bar_index != 3 || trade.entry_price != fill) {
        std::fprintf(stderr, "%s.%s NOT COMPARED: entry %s/E long %d/%d units %g/2 "
                     "bar %d/3 price %g/%g\n", row.name, side, trade.entry_id.c_str(),
                     trade.is_long, buy, trade.qty, trade.entry_bar_index, trade.entry_price, fill);
        return false;
    }
    const bool stays_open = std::isnan(row.expected_exit);
    const double expected = book.price(row.expected_exit);
    const bool ok = stays_open ? trade.open_at_end
        : !trade.open_at_end && trade.exit_id == "X" && trade.exit_bar_index == 3
            && trade.exit_price == expected;
    std::printf("%s.%s %s: open %d/%d exit '%s' bar %d price %g; expected ",
                row.name, side, ok ? "PASS" : "FAIL", trade.open_at_end, stays_open,
                trade.exit_id.c_str(), trade.exit_bar_index, trade.exit_price);
    if (stays_open) std::puts("open");
    else std::printf("X bar 3 price %g\n", expected);
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) {
        ok &= check(row, true);
        ok &= check(row, false);
    }
    return ok ? 0 : 1;
}
