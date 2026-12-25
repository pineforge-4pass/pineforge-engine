// Check the order of reported fills as the number of exits and resting
// orders grows. The bar rises through all the limits in one move.
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t epoch = 1704067200000LL;

void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

class Host final : public source::PineStrategyHost {
public:
    Host(int group, int parked, bool reverse, bool coof, bool churn, bool second)
        : group_(group), parked_(parked), reverse_(reverse), churn_(churn), second_(second) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 100000000.0;
        config.margin_long = config.margin_short = 0.0;
        config.commission_value = 0.0;
        config.slippage = 0;
        config.calc_on_order_fills = coof;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", 1.0);
        syminfo_mintick_ = 0.25;
    }

    void submit_exits() {
        for (int index = 0; index < group_; ++index) {
            const int offset = reverse_ ? group_ - index : index + 1;
            strategy_exit("exit-" + std::to_string(offset), "position",
                          100.0 + offset, na, na, na, na, 100.0, "one unit", 1.0);
        }
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0 && !entered_) {
            entered_ = true;
            strategy_entry("position", true, na, na, static_cast<double>(group_));
            for (int index = 0; index < parked_; ++index)
                strategy_order("parked-" + std::to_string(index), true, 1.0, 1.0);
        }
        if (bar >= 1 && !exits_ && live_position_size() == group_) {
            exits_ = true;
            submit_exits();
        }
        if (second_ && bar == 14 && !second_entry_) {
            second_entry_ = true;
            strategy_entry("position", true, na, na, static_cast<double>(group_));
        }
        if (second_ && bar >= 15 && !second_exits_ && live_position_size() == group_) {
            second_exits_ = true;
            submit_exits();
        }
        if (bar >= 6 && bar <= 13) {
            check_rows();
            require(pending_order_count() == parked_ + (churn_ && bar > 6),
                    "resting order count changed after the exits");
            ++samples_;
            if (churn_)
                strategy_order("unrelated", true, 1.0, bar % 2 ? 2.0 : 3.0);
        }
    }

    void check_rows() const {
        const auto count = closed_trade_count();
        require(count == static_cast<std::size_t>(group_)
                    || (second_ && count == 2 * static_cast<std::size_t>(group_)),
                "setup: exits did not produce the complete bracket group");
        const auto start = count - static_cast<std::size_t>(group_);
        double profit = 0.0;
        const auto first = closed_trade(start);
        const int entry_bar = start == 0 ? 1 : 15;
        for (int index = 0; index < group_; ++index) {
            const auto at = start + static_cast<std::size_t>(index);
            const auto row = closed_trade(at);
            // The path reaches the lowest limit first in either call order.
            const int offset = index + 1;
            require(row.exit_from_bracket && row.entry_id == "position"
                        && row.entry_time == first.entry_time && row.exit_time == first.exit_time
                        && row.entry_bar_index == entry_bar && row.exit_bar_index == entry_bar + 1,
                    "rows do not belong to the expected rise");
            require(row.exit_id == "exit-" + std::to_string(offset)
                        && row.exit_price == 100.0 + offset,
                    "exits did not fill in rising price order");
            // One unit bought at 100 and sold at 100+j earns j. The sum is
            // 1+...+g = g*(g+1)/2, with no commission or slippage.
            require(row.entry_price == 100.0 && row.qty == 1.0
                        && row.pnl == offset && row.commission == 0.0,
                    "bracket trade differs from hand arithmetic");
            profit += row.pnl;
        }
        require(profit == static_cast<double>(group_) * (group_ + 1) / 2.0,
                "closed profit differs from triangular-sum oracle");
    }

    void finish() const {
        check_rows();
        require(samples_ == 8, "setup: quiet publication window was incomplete");
        require(closed_trade_count() == static_cast<std::size_t>(second_ ? 2 * group_ : group_),
                "setup: replacement tail was incomplete");
        require(live_position_size() == 0.0, "exits left an open position");
    }

    void restart() {
        entered_ = exits_ = second_entry_ = second_exits_ = false;
        samples_ = 0;
    }

private:
    int group_, parked_;
    bool reverse_, churn_, second_, entered_ = false, exits_ = false;
    bool second_entry_ = false, second_exits_ = false;
    int samples_ = 0;
};

void exercise(int group, int parked, bool reverse, bool coof, bool churn,
              bool second = false, bool reuse = false) {
    Host host(group, parked, reverse, coof, churn, second);
    std::vector<Bar> bars;
    for (int index = 0; index < 20; ++index)
        bars.push_back({100.0, index == 2 || (second && index == 16) ? 100.5 + group : 100.5,
                        99.5, 100.0, 1.0, epoch + 60000LL * index});
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    require(host.last_error().empty(), host.last_error().c_str());
    host.finish();
    if (reuse) {
        host.restart();
        host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        require(host.last_error().empty(), host.last_error().c_str());
        host.finish();
    }
    std::printf("exit group=%d resting=%d reverse=%d fill-recalculation=%d unrelated-orders=%d\n",
                group, parked, reverse, coof, churn);
}

struct FillHost : source::PineStrategyHost {
    explicit FillHost(bool any) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.margin_long = config.margin_short = 0.0;
        config.pyramiding = 3;
        config.close_entries_rule_any = any;
        configure_pine_strategy(config);
        set_syminfo_metadata("qty_step", 1.0);
        set_syminfo_mintick(1.0);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

    std::vector<native_order::ExecutionAppliedEvent> fills;
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        fills.push_back(event);
    }
};

struct Brackets final : FillHost {
    Brackets() : FillHost(false) {}
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("lot", true, na, na, 3.0);
        if (pine_bar_index() == 1) {
            strategy_exit("near", "lot", 104.0, 80.0, na, na, na, 100.0, "", 1.0);
            strategy_exit("far", "lot", 107.0, 80.0, na, na, na, 100.0, "", 1.0);
        }
    }
};

// Rule 1. The way through a bar. Rule 13. A round.
void bracket_fill_order(bool touch_before_gap) {
    Brackets host;
    std::array<Bar, 20> bars{};
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const double price = i < 11 ? 100.0 : 109.0;
        bars[i] = {price, price, price, price, 1.0, epoch + static_cast<std::int64_t>(i) * 60000};
    }
    if (touch_before_gap) bars[10].high = 105.0;
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "5", true);
    require(host.last_error().empty(), host.last_error().c_str());
    require(host.fills.size() == 3 && host.closed_trade_count() == 2
            && host.report_trade_count() == 3 && host.get_report_trade(2).qty == 1.0,
            "expected two exits and one unit left");
    const auto& first = host.fills[1];
    const auto& second = host.fills[2];
    require(first.ordinal < second.ordinal && first.request().label == (touch_before_gap ? "near" : "far")
            && second.request().label == (touch_before_gap ? "far" : "near")
            && first.resolved_price == (touch_before_gap ? 104.0 : 109.0)
            && second.resolved_price == 109.0, "unexpected limit fill order");
    const auto a = host.closed_trade(0);
    const auto b = host.closed_trade(1);
    require(a.exit_time == b.exit_time && a.entry_incarnation == b.entry_incarnation
            && a.exit_from_bracket && b.exit_from_bracket
            && a.exit_id == first.request().label && b.exit_id == second.request().label
            && a.exit_price == first.resolved_price && b.exit_price == second.resolved_price,
            "range end moved a bracket exit away from its fill");
}

struct RepeatedEntry final : FillHost {
    using FillHost::FillHost;
    void on_source_bar(const Bar&) override {
        const auto bar = pine_bar_index();
        if (bar == 0) strategy_entry("Z", true, na, na, 2.0);
        if (bar == 1) strategy_entry("A", true, na, na, 2.0);
        if (bar == 3) strategy_entry("A", true, na, na, 3.0);
        if (bar == 2 || bar == 4) strategy_close("A");
    }
};

// Rule 15. What a fill closes.
void close_repeated_entry(bool any) {
    RepeatedEntry host(any);
    std::array<Bar, 7> bars{};
    for (std::size_t i = 0; i < bars.size(); ++i)
        bars[i] = {100.0, 100.0, 100.0, 100.0, 1.0, epoch + static_cast<std::int64_t>(i) * 60000};
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
    require(host.last_error().empty(), host.last_error().c_str());
    require(host.fills.size() == 5 && host.fills[2].closed_units == 2.0
            && host.fills[4].closed_units == 3.0, "the close did not spend the live A units");
    const auto z = host.fills[0].opened_lot_incarnation;
    const auto older = host.fills[1].opened_lot_incarnation;
    const auto newer = host.fills[3].opened_lot_incarnation;
    require(z && older && newer && z != older && older != newer && z != newer,
            "expected three distinct openings");
    const auto shown = [&](std::size_t index, std::uint64_t opening, double units, int exit_bar) {
        const auto row = host.closed_trade(index);
        return row.entry_incarnation == opening && row.qty == units && row.exit_bar_index == exit_bar;
    };
    if (any) {
        require(host.closed_trade_count() == 2 && shown(0, older, 2, 3) && shown(1, newer, 3, 5),
                "ANY did not show each A in full");
    } else {
        require(host.closed_trade_count() == 3 && shown(0, z, 2, 3)
                && shown(1, older, 2, 5) && shown(2, newer, 1, 5),
                "FIFO did not show Z, the older A and one step of the newer A");
    }
    const auto closed = [&](std::size_t index, std::uint64_t opening) {
        const auto& fill = host.fills[index];
        const auto* cuts = std::get_if<native_order::SelectedExposure>(&fill.scope);
        return cuts && cuts->incarnations.size() == 1 && cuts->incarnations.front() == opening;
    };
    require(closed(2, older) && closed(4, newer), "each close must name the A it actually took");
}
} // namespace

int main(int argc, char** argv) {
    const std::string_view selection = argc > 1 ? argv[1] : "";
    const bool scaling = argc == 1 || selection == "scaling";
    const bool publication = argc == 1 || selection == "publication";
    if (argc > 2 || !(scaling || publication)) return 2;
    try {
        if (scaling) {
            for (const int parked : {500, 1000, 2000})
                for (const int group : {64, 128, 256, 512})
                    exercise(group, parked, false, false, false);
        }
        if (publication) {
            bracket_fill_order(false);
            bracket_fill_order(true);
            close_repeated_entry(false);
            close_repeated_entry(true);
            exercise(128, 1000, true, false, false);
            exercise(128, 1000, true, true, false);
            exercise(128, 1000, true, false, true);
            exercise(64, 500, true, false, true, true, true);
        }
        if (argc == 1) std::puts("exit groups filled in price order");
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "%s\n", error.what());
        return 1;
    }
}
