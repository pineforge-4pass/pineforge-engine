#include "native_fixed_period_fixture.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <optional>
#include <vector>

namespace {
using namespace pineforge;
using Price = std::optional<double>;

struct Host final : source::PineStrategyHost {
    explicit Host(bool gaps) : gaps_on(gaps) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "75", input_tf_, true, gaps_on);
        register_security_eval(1, "5", input_tf_, false, gaps_on);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        latest.at(id) = bar.close;
        ++evaluations.at(id);
    }
    void clear_security(int id) override { latest.at(id).reset(); }
    void on_source_bar(const Bar&) override {
        for (int id : {0, 1}) reads[id].push_back(latest[id]);
    }

    bool gaps_on;
    std::array<Price, 2> latest{};
    std::array<int, 2> evaluations{};
    std::array<std::vector<Price>, 2> reads;
};
}  // namespace

int main() {
    const auto chart = native_fixed_period_fixture::input(60, 240);
    const pineforge::Bar aux[] = {chart.front(), chart.back()};
    const auto rows = native_fixed_period_fixture::input(75, 225);
    for (bool gaps : {false, true}) {
        for (bool middle : {true, false}) {
            Host host(gaps);
            auto native = rows;
            if (!middle) native.erase(native.begin() + 1);
            if (!host.set_native_security_feed("75", native.data(), static_cast<int>(native.size()))
                || !host.set_aux_security_feed(aux, 2, "5")) return 1;
            host.run(chart.data(), static_cast<int>(chart.size()), "60", "60");
            if (!host.last_error().empty() || host.reads[0].size() != chart.size()) return 2;

            // An hour without finer bars is one bar of the request itself. The third hour
            // opens in the second requested bar, so that one is there also where the
            // official bars lack it.
            // expectation corrected: the value before and no miss -> the third hour's
            // close and one miss, because a request with lookahead takes such an hour as
            // one without does. Source, CHANGELOG.md: higher timeframes "now use the chart
            // candle whenever the finer feed has no bars for that time", "with and without
            // lookahead".
            const Price carry = gaps ? Price{} : Price{rows[0].close};
            const std::vector<Price> expected{rows[0].close, carry,
                middle ? rows[1].close : chart[2].close, rows[2].close};
            if (host.reads[0] != expected || host.evaluations[0] != 3
                || host.native_security_misses() != (middle ? 0 : 1)) return 3;
            const Price prior = gaps ? Price{} : Price{aux[0].close};
            const std::vector<Price> finer{aux[0].close, prior, prior, aux[1].close};
            if (host.reads[1] != finer || host.evaluations[1] != 2) return 4;
        }
    }
    // Rows selected before the first finer input already belong to history.
    Host late(true);
    if (!late.set_native_security_feed("75", rows.data(), static_cast<int>(rows.size()))
        || !late.set_aux_security_feed(&aux[1], 1, "5")) return 5;
    late.run(chart.data(), static_cast<int>(chart.size()), "60", "60");
    const std::vector<Price> selected{rows[0].close, std::nullopt, rows[1].close, rows[2].close};
    if (!late.last_error().empty() || late.reads[0] != selected || late.evaluations[0] != 3)
        return 6;
    return 0;
}
