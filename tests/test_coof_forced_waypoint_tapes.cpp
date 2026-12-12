#include "order_print_tape_fixture.hpp"

#include <pineforge/series.hpp>

struct WaypointCase {
    const char* name;
    double capital;
    int slippage;
    double initial_quantity;
    double reentry_quantity;
    std::int64_t start;
    std::int64_t end;
    std::int64_t call;
    bool partial;
};

const WaypointCase waypoint_cases[] = {
#include "fixtures/coof_forced_waypoint/cases.inc"
};

class WaypointHost final : public pineforge::source::PineStrategyHost {
public:
    explicit WaypointHost(const WaypointCase& specification) : specification_(specification) {
        attach_pine_execution_adapter();
        pineforge::source::PineStrategyConfig configuration;
        configuration.initial_capital = specification.capital;
        configuration.margin_long = 100.0;
        configuration.margin_short = 100.0;
        configuration.slippage = specification.slippage;
        configuration.process_orders_on_close = true;
        configuration.calc_on_order_fills = true;
        configure_pine_strategy(configuration);
        set_syminfo_mintick(0.01);
        set_syminfo_pointvalue(1.0);
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("0930-1600");
        set_syminfo_type("stock");
        set_syminfo_metadata("qty_step", 1.0);
    }

    void on_source_bar(const pineforge::Bar& bar) override {
        const double position = signed_position_size();
        if (history_advances_new_bar()) positions_.push(position);
        else positions_.update(position);
        if (!specification_.partial) {
            if (bar.timestamp >= specification_.start && bar.timestamp <= specification_.end
                && position == 0.0)
                strategy_entry("L", true, order_print_tape::missing, order_print_tape::missing,
                    bar.timestamp == specification_.start
                        ? specification_.initial_quantity : specification_.reentry_quantity);
            if (position > 0.0 && positions_[1] == 0.0) strategy_close("L");
        } else {
            if (bar.timestamp == specification_.start && position == 0.0)
                strategy_entry("L", true, order_print_tape::missing, order_print_tape::missing,
                    specification_.initial_quantity);
            if (bar.timestamp == specification_.call && position == 2.0)
                strategy_close("L", "", 1.0);
            if (bar.timestamp == specification_.call && position == 1.0) strategy_close("L");
            if (bar.timestamp == specification_.call && position == 0.0)
                strategy_entry("R", true, order_print_tape::missing, order_print_tape::missing,
                    specification_.reentry_quantity);
            if (bar.timestamp > specification_.call && position > 0.0) strategy_close_all();
        }
    }

protected:
    void snapshot_script_state() override { saved_positions_ = positions_; }
    void restore_script_state() override { positions_ = saved_positions_; }
    void commit_script_state() override { saved_positions_ = positions_; }

private:
    WaypointCase specification_;
    pineforge::Series<double> positions_;
    pineforge::Series<double> saved_positions_;
};

int main() {
    int failures = 0;
    int cases = 0;
    int stream_refusals = 0;
    for (const auto& specification : waypoint_cases) {
        const std::string fixture = std::string("coof_forced_waypoint/") + specification.name;
        ++cases;
        WaypointHost batch(specification);
        failures += order_print_tape::compare(batch, fixture, "15", 0.01);
        const auto feed = order_print_tape::bars(fixture);
        WaypointHost forward(specification);
        forward.set_trade_start_time(feed.front().timestamp);
        const bool refused = !forward.stream_begin(feed.data(), 1, "15", "15")
            && forward.last_error().find("calc_on_order_fills is unsupported") != std::string::npos;
        failures += !refused;
        stream_refusals += refused;
        // No recording has these cases with the magnifier on. Here the run
        // only has to end without an error and with trades.
        WaypointHost magnified(specification);
        magnified.run(feed.data(), static_cast<int>(feed.size()), "15", "15", true, 4,
                      pineforge::MagnifierDistribution::ENDPOINTS);
        failures += !magnified.last_error().empty() || magnified.trade_count() == 0;
    }
    failures += cases != 10;
    std::printf("forced waypoint: %d TV tapes, %d unchanged COOF stream refusals, %d failures\n",
                cases, stream_refusals, failures);
    return failures == 0 ? 0 : 1;
}
