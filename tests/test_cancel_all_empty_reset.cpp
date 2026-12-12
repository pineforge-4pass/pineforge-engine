#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t step = 900'000;

class Script : public source::PineStrategyHost {
public:
    Script(int pyramiding, bool is_long) : buy(is_long) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.pyramiding = pyramiding;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.commission_value = 0.0;
        config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_string("tickerid", "AAA:XXX");
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1.0);
        set_syminfo_metadata("qty_step", 1.0);
    }

    bool play(const std::string& name) {
        constexpr int count = 4;
        std::array<Bar, count> bars{};
        for (int i = 0; i < count; ++i)
            bars[i] = {100, 101, 99, 100, 1000, (i + 1) * step};
        run(bars.data(), count, "15", "15", false);
        if (last_error().empty() && callbacks == count && calculations == 1) return true;
        std::cerr << "NOT COMPARED " << name << ": expected " << count
                  << " callbacks, one order sequence and no error, got " << callbacks
                  << " callbacks, " << calculations << " sequences and error '"
                  << last_error() << "'\n";
        return false;
    }

protected:
    const bool buy;
    int callbacks = 0;
    int calculations = 0;
};

struct PassedStop final : Script {
    explicit PassedStop(bool is_long) : Script(1, is_long) {}

    void on_source_bar(const Bar& bar) override {
        ++callbacks;
        switch (pine_bar_index()) {
        case 0:
            ++calculations;
            strategy_entry("A", buy, omitted, omitted, 3.0);
            strategy_entry("A", buy, omitted, bar.close + (buy ? -1.0 : 1.0), 2.0);
            strategy_cancel_all();
            strategy_entry("A", buy, omitted, omitted, 1.0);
            break;
        case 1:
            after_open = live_position_size();
            break;
        case 2:
            strategy_close_all();
            break;
        }
    }

    double after_open = omitted;
};

struct FarStop final : Script {
    explicit FarStop(bool is_long) : Script(3, is_long) {}

    void on_source_bar(const Bar& bar) override {
        ++callbacks;
        if (pine_bar_index() != 0) return;
        ++calculations;
        strategy_entry("B", buy, omitted, omitted, 3.0);
        strategy_entry("B", buy, omitted, bar.close * (buy ? 1.05 : 0.95), 2.0);
        strategy_cancel_all();
        strategy_close("A", "", omitted, 50.0);
    }
};

template<class Actual, class Expected>
bool check(const std::string& field, const Actual& actual, const Expected& expected) {
    if (actual == expected) return true;
    std::cerr << "FAIL " << field << ": expected " << expected << ", got " << actual << '\n';
    return false;
}

int passed_stop(bool is_long) {
    const std::string name = is_long ? "passed stop long" : "passed stop short";
    PassedStop script(is_long);
    if (!script.play(name)) return 2;
    if (!std::isfinite(script.after_open)) {
        std::cerr << "NOT COMPARED " << name << ": expected a position after the open, got "
                  << script.after_open << '\n';
        return 2;
    }
    bool ok = check(name + " position after open", script.after_open, is_long ? 1.0 : -1.0);
    const auto count = script.closed_trade_count();
    if (!check(name + " trades", count, 1U)) {
        std::cerr << "NOT COMPARED " << name << " trade fields: expected one trade, got "
                  << count << '\n';
        return 1;
    }
    const auto trade = script.get_trade(0);
    ok &= check(name + " entry ID", trade.entry_id, "A");
    ok &= check(name + " side", trade.is_long, is_long);
    ok &= check(name + " size", trade.qty, 1.0);
    return ok ? 0 : 1;
}

int far_stop(bool is_long) {
    const std::string name = is_long ? "far stop long" : "far stop short";
    FarStop script(is_long);
    if (!script.play(name)) return 2;
    bool ok = check(name + " trades", script.closed_trade_count(), 0U);
    ok &= check(name + " final position", script.live_position_size(), 0.0);
    return ok ? 0 : 1;
}
} // namespace

int main() {
    // Recorded on TradingView, a script that makes exactly these calls.
    const int passed_short = passed_stop(false);
    // Derived, not measured: the mirror of the recorded short case.
    const int passed_long = passed_stop(true);
    // Recorded on TradingView, a script that makes exactly these calls.
    const int far_short = far_stop(false);
    // Derived, not measured: the mirror of the recorded short case.
    const int far_long = far_stop(true);
    return std::max({passed_short, passed_long, far_short, far_long});
}
