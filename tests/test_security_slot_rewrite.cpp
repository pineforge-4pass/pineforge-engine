#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <cstdint>
#include <vector>

using namespace pineforge;

namespace {

struct Delivery {
    std::int64_t slot;
    int children;
    double close;
    bool complete;
    bool append;
};

struct Host final : source::PineStrategyHost {
    std::vector<Delivery> rows;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "60", input_tf_, /*lookahead_on=*/true, /*gaps_on=*/false);
    }

    void evaluate_security(int id, const Bar& bar, bool complete) override {
        rows.push_back({current_request_delivery(id).requested_slot,
                        security_eval_states_.front().current_sub_bar_count,
                        bar.close, complete, security_series_slot_is_new(id)});
    }

    void on_source_bar(const Bar&) override {}
};
}  // namespace

int main() {
    // The next hour completes the old singleton and opens its own slot. Both lie
    // before the chart, where the evaluator runs on the clock of its inputs.
    Host host;
    const Bar fine[] = {{10, 10, 10, 10, 1, 3'600'000}, {20, 20, 20, 20, 1, 7'200'000},
                        {30, 30, 30, 30, 1, 10'800'000}};
    const Bar chart[] = {{30, 30, 30, 30, 1, 10'800'000}, {40, 40, 40, 40, 1, 11'700'000}};
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    assert(host.set_aux_security_feed(fine, 3, "5"));
    host.run(chart, 2, "15", "15");
    assert(host.last_error().empty());
    const auto& rows = host.rows;
    assert(rows.size() == 4);  // the last one is the chart's own hour
    assert(rows[0].slot == 0 && rows[0].append && !rows[0].complete);
    assert(rows[1].slot == 0 && !rows[1].append && rows[1].complete);
    // General path: count inputs in the requested bucket, even when it closes later.
    // The 02:00 input starts the next hour, so the closing slot holds one input.
    assert(rows[1].children == 1);
    // Kept; no TradingView reading (probe row :2)
    assert(rows[1].close == 10);
    assert(rows[2].slot == 1 && rows[2].append && rows[2].close == 20);
}
