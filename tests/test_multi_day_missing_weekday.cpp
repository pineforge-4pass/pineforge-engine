#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;

struct Daily final : source::PineStrategyHost {
    struct Read { std::int64_t stamp; double close; bool changed; };
    std::vector<Read> reads;
    double confirmed = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "8D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) confirmed = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, confirmed,
                         tf_change(prev_bar_timestamp_, bar.timestamp, "8D",
                                   syminfo_.timezone, syminfo_.session)});
    }
};

struct EightDay final : source::PineStrategyHost {
    std::vector<Bar> bars;
    void on_source_bar(const Bar& bar) override { bars.push_back(bar); }
};

bool run(const std::vector<Bar>& bars, const char* type, const SessionDates& dates,
         std::size_t first_group_size) {
    const auto start = [&](source::PineStrategyHost& host, const char* tf) {
        host.set_syminfo_string("tickerid", "paper:loom");
        host.set_syminfo_timezone("UTC");
        host.set_syminfo_session("0800-1600:23456");
        host.set_syminfo_type(type);
        if (!dates.empty() && !host.set_symbol_calendar(dates)) {
            std::fprintf(stderr, "NOT COMPARED %s %s: expected %zu dates, calendar rejected\n",
                         type, tf, dates.size());
            return false;
        }
        host.run(bars.data(), static_cast<int>(bars.size()), "1D", tf);
        if (!host.last_error().empty() || host.symbol_calendar().size() != dates.size()) {
            std::fprintf(stderr, "NOT COMPARED %s %s: expected %zu dates and no error, got %zu '%s'\n",
                         type, tf, dates.size(), host.symbol_calendar().size(), host.last_error().c_str());
            return false;
        }
        return true;
    };

    Daily daily;
    EightDay chart;
    if (!start(daily, "1D") || !start(chart, "8D")) return false;
    if (daily.reads.size() != bars.size() || chart.bars.size() != 2) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu daily and 2 chart bars, got %zu and %zu\n",
                     type, bars.size(), daily.reads.size(), chart.bars.size());
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (daily.reads[i].stamp != bars[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED %s: expected daily stamp %lld, got %lld\n",
                         type, (long long)bars[i].timestamp, (long long)daily.reads[i].stamp);
            return false;
        }
    }

    // multi_day_periods.hpp: the last trading date in the group supplies its close.
    const double close = bars[first_group_size - 1].close;
    // multi_day_periods.hpp: the next trading date opens the next chart bar.
    const auto next = bars[first_group_size].timestamp;
    bool ok = true;
    if (chart.bars[0].timestamp != bars.front().timestamp || chart.bars[0].close != close
        || chart.bars[1].timestamp != next) {
        std::fprintf(stderr, "FAIL %s chart: expected open/close/next %lld/%g/%lld, got %lld/%g/%lld\n",
                     type, (long long)bars.front().timestamp, close, (long long)next,
                     (long long)chart.bars[0].timestamp, chart.bars[0].close,
                     (long long)chart.bars[1].timestamp);
        ok = false;
    }
    for (std::size_t i = 0; i <= first_group_size; ++i) {
        const auto& read = daily.reads[i];
        // multi_day_periods.hpp: the request finishes on the group's eighth trading date.
        const double visible = i + 1 < first_group_size ? 0 : close;
        // multi_day_periods.hpp: timeframe.change marks the first date of the new group.
        const bool changed = i == first_group_size;
        if (read.close == visible && read.changed == changed) continue;
        std::fprintf(stderr, "FAIL %s daily bar %zu: expected request/change %g/%d, got %g/%d\n",
                     type, i, visible, changed, read.close, read.changed);
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    // The year starts on Monday. The first Wednesday has no bar.
    constexpr auto first = native_calendar::native_civil_days(2035, 1, 1) * kMsPerDay;
    constexpr std::int64_t hour = 3'600'000;
    SessionDates weekdays;
    std::vector<Bar> bars;
    for (int d = 0; d < 28; ++d) {
        if (d % 7 >= 5) continue;
        const auto open = first + d * kMsPerDay + 8 * hour;
        weekdays.emplace_back(open, open + 8 * hour);
        if (d == 2 || d > 14) continue;
        const double price = 831 + d;
        bars.push_back({price, price, price, price, 1, open});
    }
    // multi_day_periods.hpp: a listed feed counts its eight actual sessions.
    bool ok = run(bars, "stock", {}, 8);
    // multi_day_periods.hpp: a quote stream counts the missing weekday, leaving seven bars.
    ok &= run(bars, "cfd", {}, 7);
    // multi_day_periods.hpp: a supplied session calendar counts its listed Wednesday too.
    ok &= run(bars, "stock", weekdays, 7);
    return ok ? 0 : 1;
}
