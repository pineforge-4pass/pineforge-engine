// Rule 17: the margin look divides the sum of the booked entries once.
// Rounding a running average after each fill changes all eight recorded decisions.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_adapter.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iomanip>
#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;

constexpr double tick = 0.01;
constexpr double market = std::numeric_limits<double>::quiet_NaN();
constexpr int fill_bars[] = {1, 2, 4};
constexpr int next_bar = 5, exit_bar = 6;

// Prices are integer ticks. Compare the booked doubles directly to tick products.
struct Prices {
    int open, high, low, close;
};

struct Case {
    bool is_long;
    double capital;
    int qty[3];
    int first, second;
    Prices third, next;
    int exit_open;
    int first_call;  // One unit on next_bar, or zero for no call.
};

// TradingView readings, in recording order.
constexpr Case cases[] = {
    {true, 893.39, {3, 2, 1}, 14981, 14748,
     {14900, 15349, 14861, 15312}, {15266, 15280, 15129, 15183}, 15283, 15266},
    {true, 1812.42, {6, 4, 1}, 16321, 16637,
     {16768, 16934, 16690, 16924}, {17006, 17099, 16819, 16849}, 16982, 17006},
    {true, 3055.07, {7, 5, 6}, 17076, 16915,
     {16900, 17370, 16894, 17073}, {17294, 17438, 17205, 17275}, 17315, 0},
    {true, 2662.39, {7, 4, 4}, 17669, 17855,
     {17784, 17803, 17440, 17461}, {17403, 17488, 17194, 17431}, 17457, 0},
    {false, 1126.00, {4, 1, 1}, 16935, 17552,
     {17424, 17682, 17335, 17665}, {17638, 17943, 17621, 17923}, 17918, 17943},
    {false, 978.16, {1, 4, 2}, 13216, 13501,
     {13431, 13502, 13308, 13358}, {13647, 13707, 13245, 13348}, 13178, 13707},
    {false, 2567.02, {2, 7, 1}, 21979, 22474,
     {22402, 23215, 22398, 22986}, {23085, 24019, 23081, 23826}, 23412, 0},
    {false, 1024.25, {1, 4, 1}, 16122, 16459,
     {16509, 16539, 16403, 16523}, {16610, 16741, 16565, 16647}, 16580, 0},
};

Bar bar(int index, Prices p) {
    return {p.open * tick, p.high * tick, p.low * tick, p.close * tick,
            1.0, 1'704'067'200'000LL + index * 900'000LL};
}

Bar flat(int index, int price) {
    return bar(index, {price, price, price, price});
}

struct Fill {
    int bar;
    double price, units;
};

class Book final : public source::PineStrategyHost {
public:
    explicit Book(const Case& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = row.capital;
        config.pyramiding = 3;
        config.margin_long = config.margin_short = 100;
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(tick);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        const int index = pine_bar_index();
        constexpr const char* ids[] = {"A", "B", "C"};
        for (int i = 0; i < 3; ++i) {
            if (index == fill_bars[i] - 1)
                strategy_entry(ids[i], row_.is_long, market, market, row_.qty[i]);
        }
        if (index == next_bar) strategy_close_all();
    }

    // Capture the original sizes before a call can split a lot into trade rows.
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.opened_units != 0)
            entries.push_back({fill.interval_index(), fill.resolved_price, fill.opened_units});
    }

    std::vector<Fill> entries;

private:
    const Case& row_;
};

bool check(const Case& row) {
    Book book(row);
    // At the second close cases 3 and 4 cannot afford the third order.
    // Give it a separate signal below its fill price, with just two lots held.
    const Bar bars[] = {
        flat(0, row.first), flat(1, row.first), flat(2, row.second),
        flat(3, row.third.low), bar(4, row.third),
        bar(next_bar, row.next), flat(exit_bar, row.exit_open),
    };
    book.run(bars, exit_bar + 1, "15", "15");
    if (book.last_run_status() || !book.last_error().empty() ||
        book.script_bars_processed() != exit_bar + 1 || book.entries.size() != 3) {
        std::cerr << "NOT COMPARED: status " << book.last_run_status() << "/0, error '"
                  << book.last_error() << "'/'', bars " << book.script_bars_processed()
                  << '/' << exit_bar + 1 << ", entry fills " << book.entries.size() << "/3";
        return false;
    }

    std::cerr << "compared first margin call (bar, price, quantity) and the three entry fills; "
                 "not compared: rows after the first call, profit, commission";
    bool ok = true;
    for (int i = 0; i < 3; ++i) {
        const auto& entry = book.entries[i];
        const double price = bars[fill_bars[i]].open;
        const double units = row.is_long ? row.qty[i] : -row.qty[i];
        if (entry.bar != fill_bars[i] || entry.price != price || entry.units != units) {
            std::cerr << "; entry " << i + 1 << " bar " << entry.bar << '/' << fill_bars[i]
                      << " price " << entry.price << '/' << price << " signed units "
                      << entry.units << '/' << units;
            ok = false;
        }
    }

    double exited = 0;
    for (int i = 0; i < book.trade_count(); ++i) {
        const auto trade = book.get_trade(i);
        if (trade.exit_comment == "Margin call") {
            if (row.first_call && trade.exit_bar_index == next_bar &&
                trade.exit_price == row.first_call * tick && trade.qty == 1)
                return ok;
            std::cerr << "; first call bar " << trade.exit_bar_index << " price "
                      << trade.exit_price << " quantity " << trade.qty;
            if (row.first_call)
                std::cerr << ", expected bar " << next_bar << " price " << row.first_call * tick
                          << " quantity 1";
            else
                std::cerr << ", expected no call";
            return false;
        }
        if (!row.first_call) {
            if (trade.exit_bar_index != exit_bar || trade.exit_price != row.exit_open * tick) {
                std::cerr << "; exit bar " << trade.exit_bar_index << '/' << exit_bar
                          << " price " << trade.exit_price << '/' << row.exit_open * tick;
                ok = false;
            }
            exited += trade.qty;
        }
    }
    if (row.first_call) {
        std::cerr << "; no call, expected bar " << next_bar << " price " << row.first_call * tick
                  << " quantity 1";
        return false;
    }
    const double whole = row.qty[0] + row.qty[1] + row.qty[2];
    if (exited != whole || book.live_position_size() != 0) {
        std::cerr << "; exit quantity " << exited << '/' << whole
                  << " end position " << book.live_position_size() << "/0";
        return false;
    }
    return ok;
}
} // namespace

int main() {
    std::cerr << std::setprecision(17);
    int number = 0, failures = 0;
    for (const auto& row : cases) {
        std::cerr << "case " << ++number << ": ";
        const bool ok = check(row);
        std::cerr << (ok ? " PASS\n" : " FAIL\n");
        if (!ok) ++failures;
    }
    return failures ? 1 : 0;
}
