#include <pineforge/pineforge.h>
#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp step = 1'800'000;
constexpr Stamp day = 48 * step;
constexpr Stamp start = 1'893'542'400'000 + 16 * step;

struct Chart final : source::PineStrategyHost {
    struct Row {
        Stamp at, open;
        bool change, first, last;
        double confirmed;
    };
    std::vector<Row> rows;
    double confirmed = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) confirmed = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        const auto open = pine_time(bar.timestamp, "D", "", "", session_timeframe(), tz, hours);
        const bool change = !rows.empty() && tf_change(rows.back().at, bar.timestamp, "D", tz, hours);
        rows.push_back({bar.timestamp, open, change, session_isfirstbar_, session_islastbar_, confirmed});
    }
};

bool read(Chart& chart, int result, std::initializer_list<Stamp> stamps) {
    if (result != 0) {
        std::cerr << "NOT COMPARED: expected setter result 0, got " << result << '\n';
        return false;
    }
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("0800-1100:23456");
    std::vector<Bar> bars;
    for (const auto stamp : stamps) {
        const double price = 40 + static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, stamp});
    }
    chart.run(bars.data(), static_cast<int>(bars.size()), "30", "30");
    if (chart.last_run_status() || !chart.last_error().empty() || chart.rows.size() != bars.size()) {
        std::cerr << "NOT COMPARED: expected status 0, no error and " << bars.size()
                  << " bars, got " << chart.last_run_status() << ", '" << chart.last_error()
                  << "' and " << chart.rows.size() << " bars\n";
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (chart.rows[i].at != bars[i].timestamp) {
            std::cerr << "NOT COMPARED: expected bar " << bars[i].timestamp
                      << ", got " << chart.rows[i].at << '\n';
            return false;
        }
    }
    return true;
}

bool piece_edges() {
    Chart chart;
    const auto result = strategy_add_syminfo_session_holiday(static_cast<BacktestEngine*>(&chart), 20300103);
    if (!read(chart, result, {start, start + 5 * step, start + day, start + day + 2 * step,
                              start + 2 * day, start + 2 * day + 5 * step})) return false;
    // Rule: each piece has its own first and last bar even when both pieces share a day; made-up dates and prices
    const auto& rows = chart.rows;
    if (rows[2].first && rows[3].last && rows[4].first && rows[5].last) return true;
    std::cerr << "FAIL: expected first/last for each piece 1/1 and 1/1, got "
              << rows[2].first << '/' << rows[3].last << " and "
              << rows[4].first << '/' << rows[5].last << '\n';
    return false;
}

bool piece_day() {
    Chart chart;
    const auto result = strategy_add_syminfo_session_holiday(static_cast<BacktestEngine*>(&chart), 20300103);
    if (!read(chart, result, {start, start + 5 * step, start + day, start + day + 2 * step,
                              start + 2 * day, start + 2 * day + 5 * step})) return false;
    // Rule: a holiday's piece and the next session are one trading day; made-up dates and prices
    const auto& rows = chart.rows;
    if (rows[2].change && !rows[4].change && rows[4].open == rows[2].open) return true;
    std::cerr << "FAIL: expected day changes 1/0 and one daily open, got " << rows[2].change << '/'
              << rows[4].change << " and opens " << rows[2].open << '/' << rows[4].open << '\n';
    return false;
}

bool missing_day() {
    Chart chart;
    const auto result = strategy_add_syminfo_session_correction(
        static_cast<BacktestEngine*>(&chart), 20300103, "0800-0900");
    if (!read(chart, result, {start, start + 5 * step, start + day, start + day + step,
                              start + day + 2 * step, start + 2 * day})) return false;
    // Rule: an unowned bar has no daily open or change and cannot start the next comparison; made-up dates and prices
    const auto& rows = chart.rows;
    if (is_na(rows[4].open) && !rows[4].change && !rows[5].change
        && rows[3].confirmed == 43 && rows[4].confirmed == 43) return true;
    std::cerr << "FAIL: expected missing open, changes 0/0, confirmed 43/43; got "
              << rows[4].open << ", " << rows[4].change << '/' << rows[5].change << ", "
              << rows[3].confirmed << '/' << rows[4].confirmed << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = piece_edges();
    ok &= piece_day();
    ok &= missing_day();
    return ok ? 0 : 1;
}
