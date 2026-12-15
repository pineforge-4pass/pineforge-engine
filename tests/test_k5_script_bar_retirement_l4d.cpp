// After cancellation the entry and order leave the book and do not fill
// when the next chart bar reaches both buy limits.
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();

struct Path {
    int minutes;
    bool magnified;
    bool sparse;
};

double chart_open(int i) {
    return 100 + (i % 5) * 0.25;
}

std::vector<Bar> feed(Path path, int count) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i) {
        const int bucket = i + (path.sparse ? i / 7 : 0);
        for (int m = 0; m < path.minutes; ++m) {
            if (path.sparse && m > 0 && m < path.minutes - 1 && (m + i) % 3 == 0) continue;
            const double price = chart_open(i);
            bars.push_back({price, price + 1, price - 1, price, 1000,
                            1736121600000LL + (bucket * path.minutes + m) * 60000LL});
        }
    }
    return bars;
}

struct Script final : source::PineStrategyHost {
    bool trading;
    std::vector<int> calculations;

    Script(bool trade, bool recalculate) : trading(trade) {
        source::PineStrategyConfig config;
        config.pyramiding = 2;
        config.calc_on_order_fills = recalculate;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1);
    }

    void check_book(bool pending) {
        std::vector<std::string> names;
        link_.standing_orders([&](const source::OrderLink::StandingOrder& row) {
            names.emplace_back(row.id);
            if (row.id == "parked" && (row.limit != 1 || row.units != 1))
                throw std::runtime_error("resting order lost its terms");
            return true;
        });
        const std::vector<std::string> root{"parked"};
        const std::vector<std::string> all{"parked", "cancel-entry", "cancel-order"};
        if (names != (pending ? all : root))
            throw std::runtime_error("wrong standing orders at a cancellation boundary");
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        const int next = static_cast<int>(calculations.size());
        if (i == next) calculations.push_back(0);
        else if (i < 0 || i != next - 1) throw std::runtime_error("missing chart calculation");
        if (++calculations.back() > 1) return;
        if (trading) {
            if (i % 8 == 0) strategy_entry("L", true, missing, missing, 1);
            if (i % 8 == 2) strategy_close("L");
            if (i % 8 == 4) strategy_order("raw", true, 1);
            if (i % 8 == 6) strategy_order("raw", false, 1);
            return;
        }
        if (i == 0) strategy_order("parked", true, 1, 1);
        check_book(false);
        // Under rule 13 a buy limit is reached at or below its price.
        // Every low is between 99 and 100, well above the parked bid.
        strategy_entry("cancel-entry", true, 100, missing, 1);
        strategy_order("cancel-order", true, 1, 100.25);
        check_book(true);
        strategy_cancel("cancel-entry");
        strategy_cancel("cancel-order");
        check_book(false);
    }
};

void play(Path path, int count, bool trading = false, bool recalculate = false) {
    const auto bars = feed(path, count);
    Script host(trading, recalculate);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", path.minutes == 1 ? "1" : "15",
             path.magnified, 4, MagnifierDistribution::ENDPOINTS);
    const int trades = trading ? count / 4 : 0;
    if (host.last_run_status() || !host.last_error().empty()
        || static_cast<int>(host.calculations.size()) != count || host.trade_count() != trades) {
        std::cerr << "NOT COMPARED: chart bars " << host.calculations.size() << '/' << count
                  << ", trades " << host.trade_count() << '/' << trades
                  << ", status " << host.last_run_status() << "/0 " << host.last_error() << '\n';
        throw std::runtime_error("incomplete chart run");
    }
    if (host.live_position_size() != 0) throw std::runtime_error("expected a flat position");
    // Every even bar sends one call that fills at the next open. Only
    // those odd bars get an extra calculation when enabled.
    for (int i = 0; i < count; ++i) {
        const int expected = trading && recalculate && i % 2 == 1 ? 2 : 1;
        if (host.calculations[i] != expected)
            throw std::runtime_error("wrong calculation count on chart bar " + std::to_string(i));
    }
    for (int i = 0; i < trades; ++i) {
        const int entry = 4 * i + 1;
        const int exit = entry + 2;
        const auto trade = host.get_trade(i);
        if (trade.entry_bar_index != entry || trade.exit_bar_index != exit
            || !trade.is_long || trade.qty != 1 || trade.entry_price != chart_open(entry)
            || trade.exit_price != chart_open(exit))
            throw std::runtime_error("wrong next-open trade at index " + std::to_string(i));
    }
}
} // namespace

int main() {
    try {
        for (const auto path : {Path{1, false, false}, Path{15, false, false},
                                Path{15, true, false}, Path{15, false, true}, Path{15, true, true}}) {
            play(path, 24);
            play(path, 96);
            for (bool recalculate : {false, true})
                play(path, 32, true, recalculate);
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
