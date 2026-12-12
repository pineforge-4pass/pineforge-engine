// Derived, not measured: when a turn costs too much, only the close is
// sent. Its size is the whole number of steps held, even if adding the
// booked lots puts their sum just below the grid.
#include <pineforge/bar.hpp>
#include <pineforge/native_order.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <limits>
#include <string>
#include <variant>

namespace {
using namespace pineforge;

constexpr double step = 0.1;
constexpr int lots = 100;
constexpr double market = std::numeric_limits<double>::quiet_NaN();
enum class Turn { Entry, Order };

class Book final : public source::PineStrategyHost {
public:
    Book(bool start_long, Turn turn) : start_long_(start_long), turn_(turn) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 200;
        config.margin_long = config.margin_short = 100;
        config.pyramiding = lots;
        config.commission_value = 0;
        config.slippage = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", step);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 1) strategy_entry("first", start_long_, market, market, 2 * step);
        if (bar == 2) strategy_close("first", "half", market, 50);
        if (bar == 3) {
            // The half left on the first lot and each addition hold one step.
            for (int i = 1; i < lots; ++i)
                strategy_entry(std::to_string(i), start_long_, market, market, step);
        }
        if (bar != 4) return;
        held = live_position_size();
        closed = trade_count();
        // Even after subtracting the held units, the order would open
        // far more than the account can buy at the constant mark.
        if (turn_ == Turn::Entry) strategy_entry("turn", !start_long_, market, market, 100);
        else strategy_order("turn", !start_long_, 100);
    }

    double held = 0;
    int closed = 0;

private:
    bool start_long_;
    Turn turn_;
};

bool check(const char* name, bool start_long, Turn turn) {
    constexpr int count = 6;
    Bar bars[count];
    for (int i = 0; i < count; ++i)
        bars[i] = {10, 10, 10, 10, 1, (i + 1) * 60'000};
    Book book(start_long, turn);
    book.run(bars, count, "1", "1");

    const bool on_grid = native_order::quantity_on_grid(book.held, step);
    const int expected = start_long ? lots : -lots;
    if (book.last_run_status() != 0 || !book.last_error().empty()
        || book.script_bars_processed() != count || book.closed != 1
        || std::round(book.held / step) != expected || on_grid) {
        std::fprintf(stderr, "%s NOT COMPARED: status %d/0 error '%s'/'' bars %lld/%d "
                     "closed %d/1 held %.17g/%g on grid %d/0 (actual/expected)\n",
                     name, book.last_run_status(), book.last_error().c_str(),
                     static_cast<long long>(book.script_bars_processed()), count,
                     book.closed, book.held, expected * step, on_grid);
        return false;
    }

    bool retained = false;
    int off_grid = 0;
    for (const auto& row : book.native_events(0)) {
        if (!row.command) continue;
        retained = true;
        const auto* rejection = std::get_if<native_order::RejectedEvent>(&*row.command);
        if (rejection && rejection->reason == native_order::RequestRejectReason::OffGrid)
            ++off_grid;
    }
    if (!retained) {
        std::fprintf(stderr, "%s NOT COMPARED: retained command events 0/expected at least 1\n", name);
        return false;
    }
    if (book.live_position_size() != 0 || off_grid != 0) {
        std::fprintf(stderr, "%s FAIL: position %.17g/0 OffGrid %d/0 (actual/expected)\n",
                     name, book.live_position_size(), off_grid);
        return false;
    }
    return true;
}
} // namespace

int main() {
    bool ok = check("long to sell entry", true, Turn::Entry);
    ok &= check("short to buy entry", false, Turn::Entry);
    ok &= check("long to sell order", true, Turn::Order);
    ok &= check("short to buy order", false, Turn::Order);
    return ok ? 0 : 1;
}
