#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <vector>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();

struct ScaleOut final : source::PineStrategyHost {
    ScaleOut(double buy, double sell) : second_buy(buy), second_sell(sell) {
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        positions.push_back(signed_position_size());
        if (pine_bar_index() == 0) {
            strategy_order("small", true, 3, 99);
            strategy_order("large", true, 5, second_buy);
        }
        if (pine_bar_index() == 1) {
            strategy_exit("first", "large", 101, omitted, omitted, omitted, omitted,
                          60, {}, omitted, "scale");
            strategy_exit("second", "large", second_sell, omitted, omitted, omitted, omitted,
                          100, {}, 2, "scale");
        }
        if (pine_bar_index() == 2) strategy_close_all("rest");
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        quantities.push_back(event.filled_working);
    }

    double second_buy, second_sell;
    std::vector<double> positions, quantities;
};

struct Slice {
    const char* entry;
    const char* exit;
    int bar;
    double price, qty, pnl;
};

bool check(double buy, double sell, const std::vector<double>& fills, const std::vector<Slice>& expected) {
    const Bar bars[] = {
        {100, 100, 100, 100, 1,  900'000},
        { 97,  97,  97,  97, 1, 1'800'000},
        {103, 103, 103, 103, 1, 2'700'000},
        { 99,  99,  99,  99, 1, 3'600'000},
    };
    ScaleOut host(buy, sell);
    host.run(bars, 4, "15", "15");
    if (!host.last_error().empty() || host.positions.size() != 4 || host.quantities.size() != fills.size()
        || host.closed_trade_count() != expected.size()) {
        std::cerr << "NOT COMPARED limits " << buy << '/' << sell << ": error '"
                  << host.last_error() << "'/'' closes " << host.positions.size()
                  << "/4 fills " << host.quantities.size() << '/' << fills.size()
                  << " slices " << host.closed_trade_count() << '/' << expected.size() << '\n';
        return false;
    }
    // A close-all can be one execution but two FIFO rows.
    for (std::size_t i = 0; i < fills.size(); ++i) {
        if (host.quantities[i] != fills[i]) {
            std::cerr << "FAIL limits " << buy << '/' << sell << " fill " << i << " qty "
                      << host.quantities[i] << " expected " << fills[i] << '\n';
            return false;
        }
    }
    // Derived from recorded rules 4, 7, 10, 13, 14 (order model v5); reading pending
    const double positions[] = {0, 8, 5, 0};
    for (std::size_t i = 0; i < host.positions.size(); ++i) {
        if (host.positions[i] != positions[i]) {
            std::cerr << "FAIL bar " << i << " position " << host.positions[i]
                      << " expected " << positions[i] << '\n';
            return false;
        }
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto t = host.closed_trade(i);
        const auto& e = expected[i];
        // Derived from recorded rules 1, 13, 15, 17 (order model v5); reading pending
        if (!t.is_long || t.entry_id != e.entry || t.entry_bar_index != 1 || t.entry_price != 97
            || t.exit_comment != e.exit || t.exit_bar_index != e.bar || t.exit_price != e.price
            || t.qty != e.qty || t.pnl != e.pnl) {
            std::cerr << "FAIL limits " << buy << '/' << sell << " slice " << i << ": "
                      << t.entry_id << ' ' << t.entry_bar_index << '@' << t.entry_price
                      << " -> " << t.exit_comment << ' ' << t.exit_bar_index << '@' << t.exit_price
                      << " qty/pnl " << t.qty << '/' << t.pnl << " expected " << e.entry
                      << " 1@97 -> " << e.exit << ' ' << e.bar << '@' << e.price
                      << " qty/pnl " << e.qty << '/' << e.pnl << '\n';
            return false;
        }
    }
    return true;
}
} // namespace

int main() {
    // Same mechanism as TradingView capture cnp2 (shared reduce limits split 2 + 1);
    // these values are synthetic, not from that capture.
    // Derived from recorded rules 7, 10, 13, 14, 15, 17 (order model v5); reading pending
    // Lower buy first. Higher sell takes two, reducing the 60% order from three to one.
    bool ok = check(98, 102, {5, 3, 2, 1, 5}, {
        {"large", "second", 2, 103, 2, 12},
        {"large", "first",  2, 103, 1,  6},
        {"large", "rest",   3,  99, 2,  4},
        {"small", "rest",   3,  99, 3,  6}});
    // Derived from recorded rules 7, 10, 13, 14, 15, 17 (order model v5); reading pending
    // Equal buys: the older small lot is listed first even though both exits name large.
    ok &= check(99, 102, {3, 5, 2, 1, 5}, {
        {"small", "second", 2, 103, 2, 12},
        {"small", "first",  2, 103, 1,  6},
        {"large", "rest",   3,  99, 5, 10}});
    // Derived from recorded rules 7, 10, 13, 14, 15, 17 (order model v5); reading pending
    // Equal sells: the first claim trades three and reduces its peer to zero.
    ok &= check(98, 101, {5, 3, 3, 5}, {
        {"large", "first", 2, 103, 3, 18},
        {"large", "rest",  3,  99, 2,  4},
        {"small", "rest",  3,  99, 3,  6}});
    return ok ? 0 : 1;
}
