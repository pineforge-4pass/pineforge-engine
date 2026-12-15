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
        // Gaps keep the evaluator on its input clock, without projection.
        register_security_eval(0, "60", input_tf_, /*lookahead_on=*/true, /*gaps_on=*/true);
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
    // The next hour completes the old singleton and opens its own slot.
    Host host;
    const Bar chart[] = {{10, 10, 10, 10, 1, 3'600'000}, {20, 20, 20, 20, 1, 7'200'000}};
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    host.run(chart, 2, "15", "15");
    assert(host.last_error().empty());
    const auto& rows = host.rows;
    assert(rows.size() == 3);
    assert(rows[0].slot == 0 && rows[0].append && !rows[0].complete);
    assert(rows[1].slot == 0 && !rows[1].append && rows[1].complete);
    // General path: count inputs in the requested bucket, even when it closes later.
    // expectation corrected: 2 -> 1, because the 02:00 input belongs to the next hour.
    assert(rows[1].children == 1);
    // Kept; no TradingView reading (probe row :2)
    assert(rows[1].close == 10);
    assert(rows[2].slot == 1 && rows[2].append && rows[2].close == 20);
}
