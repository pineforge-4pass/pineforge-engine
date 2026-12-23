#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

struct Case {
    const char* name;
    bool on_close, magnifier, reissue_exit, shared_oca;
};

class Host final : public source::PineStrategyHost {
public:
    Host(const Case& c, bool buy) : c_(c), buy_(buy) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.pyramiding = 1;
        config.process_orders_on_close = c.on_close;
        config.calc_on_order_fills = false;
        config.margin_long = config.margin_short = 100;
        config.commission_value = 0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == last_bar_) return;
        last_bar_ = bar;
        positions.push_back(live_position_size());
        if (bar == 0) {
            const char* group = c_.shared_oca ? "entries" : "";
            const int effect = c_.shared_oca ? 1 : 0;
            strategy_entry("market", buy_, kNaN, kNaN, kNaN, {}, group, effect);
            strategy_entry("stop", buy_, kNaN, buy_ ? 108 : 92, kNaN, {}, group, effect);
        }
        if (c_.reissue_exit)
            strategy_exit("market-exit", "market", kNaN, buy_ ? 80 : 120);
    }

    void on_native_applied_event(const native_order::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.push_back(fill.request().label);
    }

    std::vector<double> positions;
    std::vector<std::string> fills;

private:
    const Case& c_;
    bool buy_;
    int last_bar_ = -1;
};

int trade_row(const Case& c, bool buy) {
    const auto bar = [](int i, double high, double low) {
        return Bar{100, high, low, 100, 1000, 1775088000000LL + i * 900000LL};
    };
    // The market can fill at bar 0's close or bar 1's open. Neither entry
    // stop is reached until bar 3; the market exit stays outside every bar.
    const std::array<Bar, 5> bars{
        bar(0, 101, 99), bar(1, 101, 99), bar(2, 101, 99),
        bar(3, 110, 90), bar(4, 110, 90)};
    Host host(c, buy);
    host.run(bars.data(), static_cast<int>(bars.size()), "15", "15", c.magnifier);
    const std::string row = std::string(c.name) + (buy ? "/long" : "/short");
    const double held = buy ? 1 : -1;
    if (host.last_run_status() != 0 || !host.last_error().empty()
        || host.positions.size() != bars.size() || host.positions[0] != 0
        || host.positions[1] != held) {
        std::cerr << "NOT COMPARED " << row << ": expected status=0 error='' bars=" << bars.size()
                  << " initial=0 before touch=" << held << "; actual status=" << host.last_run_status()
                  << " error='" << host.last_error() << "' bars=" << host.positions.size()
                  << " initial=" << (host.positions.empty() ? kNaN : host.positions[0])
                  << " before touch=" << (host.positions.size() < 2 ? kNaN : host.positions[1]) << '\n';
        return 2;
    }
    if (host.fills.size() != 1 || host.fills.front() != "market"
        || !std::all_of(host.positions.begin() + 1, host.positions.end(),
                        [held](double pos) { return pos == held; })
        || host.live_position_size() != held) {
        std::cerr << "FAIL " << row << ": expected only market, held=" << held << "; actual fills:";
        for (const auto& id : host.fills) std::cerr << ' ' << id;
        std::cerr << "; positions:";
        for (double pos : host.positions) std::cerr << ' ' << pos;
        std::cerr << "; final=" << host.live_position_size() << '\n';
        return 1;
    }
    std::cout << "PASS " << row << ": only market filled, held=" << held << '\n';
    return 0;
}

} // namespace

int main() {
    const Case cases[] = {
        {"r1/reissued exit", true, true, true, false},   // measured on TradingView with owned scripts (2026-12-05)
        {"r2/OCA cancel", true, true, false, true},      // measured on TradingView with owned scripts (2026-12-05)
        {"r3/next open", false, false, false, false},    // measured on TradingView with owned scripts (2026-12-05)
        {"r3/reissued exit", false, false, true, false}, // measured on TradingView with owned scripts (2026-12-05)
    };
    int result = 0;
    for (const auto& c : cases) {
        for (bool buy : {true, false}) {
            const int rc = trade_row(c, buy);
            if (rc == 2) return rc;
            result |= rc;
        }
    }
    return result;
}
