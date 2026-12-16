#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <variant>

namespace {
using namespace pineforge;
namespace no = native_order;
constexpr double no_price = std::numeric_limits<double>::quiet_NaN();
constexpr int bars_count = 5;

void need(bool condition, const char* observation) {
    if (!condition) throw std::runtime_error(observation);
}

class WaitingExitHost final : public source::PineStrategyHost {
public:
    explicit WaitingExitHost(bool hidden) : hidden(hidden) {
        source::PineStrategyConfig config;
        config.close_entries_rule_any = true;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.25);
    }

    void on_source_bar(const Bar&) override {
        ++callbacks;
        switch (pine_bar_index()) {
        case 0: strategy_entry("Long", true, no_price, no_price, 2); break;
        case 1:
            need(live_position_size() == 2, "expected the original long");
            strategy_exit("Guard", "", 120, hidden ? no_price : 80);
            break;
        case 2:
            // expectation corrected: 2 -> 1, because the optional stop shares the limit's row.
            need(projected_guards() == 1, "expected the long's limit and optional stop");
            strategy_order("Park", true, 1, 50);
            strategy_entry("Flip", false, no_price, no_price, 1);
            break;
        case 3:
            projected_after = projected_guards();
            need(pending_order_count() == 1, "expected only Park after the reversal");
            break;
        }
    }

    int compare() const {
        need(last_run_status() == 0 && callbacks == bars_count && reversals == 1,
             "expected a completed run with one reversal");
        // Cross both old prices and let the independent bid close the
        // short (derived from rules 9 and 15, not measured).
        const bool ok = projected_after == 0 && trade_count() == 2 && live_position_size() == 0
            && get_trade(0).entry_id == "Long" && get_trade(0).exit_id == "Flip"
            && get_trade(1).entry_id == "Flip" && get_trade(1).exit_id == "Park"
            && get_trade(1).exit_price == 50 && !pending_order_count();
        (ok ? std::cout : std::cerr) << (ok ? "PASS" : "FAIL")
            << (hidden ? " global limit" : " global bracket") << ": guards "
            << projected_after << "/0 trades " << trade_count() << "/2 held "
            << live_position_size() << "/0\n";
        return ok ? 0 : 1;
    }

private:
    int projected_guards() const {
        int found = 0;
        const auto& view = pending_intent_view();
        for (int i = 0; i < view.size(); ++i) {
            pf_pending_order_v1_t row{};
            need(view.copy_v1(i, &row) == 0, "could not copy the source book");
            if (std::string(row.id) != "Guard") continue;
            need(row.from_entry[0] == '\0' && !row.is_long && row.qty == 2
                 && row.limit_price == 120 && (hidden ? std::isnan(row.stop_price) : row.stop_price == 80),
                 "expected a sell exit covering two Long units");
            ++found;
        }
        return found;
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label != "Flip") return;
        ++reversals;
        need(fill.interval_index() == 3 && fill.closed_units == 2 && fill.opened_units == -1,
             "expected a reversal beside the resting parent");
    }

    const bool hidden;
    int callbacks = 0, reversals = 0, projected_after = -1;
};
}  // namespace

int main() {
    std::array<Bar, bars_count> bars{};
    for (int i = 0; i < bars_count; ++i)
        bars[i] = {100, 101, 99, 100, 1000, 1704067200000LL + i * 60000LL};
    bars.back().high = 121;
    bars.back().low = 49;
    int status = 0;
    for (bool hidden : {true, false}) {
        try {
            WaitingExitHost host(hidden);
            host.run(bars.data(), bars_count);
            if (!host.last_error().empty()) throw std::runtime_error(host.last_error());
            if (host.compare() != 0 && status == 0) status = 1;
        } catch (const std::exception& e) {
            std::cerr << "NOT COMPARED " << (hidden ? "hidden global exit" : "global exit ended by its parent")
                      << ": " << e.what() << '\n';
            status = 2;
        }
    }
    return status;
}
