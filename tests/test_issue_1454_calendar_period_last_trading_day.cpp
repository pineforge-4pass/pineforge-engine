// Not measured on TradingView: invented bars; the expected values follow the rule stated in #1454.
#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <utility>
#include <vector>

namespace {

using pineforge::Bar;
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t day = 1440 * minute;
// Monday, February 1, 2027 at 09:00 UTC. Four weeks fit in this invented calendar.
constexpr std::int64_t first = 20'850 * day + 9 * 60 * minute;

struct Reading {
    int count = 0;
    double close = 0;  // All prices are positive; zero means no confirmed bar yet.
};

struct Seen {
    Reading week, month;
};

class PeriodCloses final : public pineforge::source::PineStrategyHost {
public:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, false, false);
        register_security_eval(1, "M", input_tf_, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (!complete) return;
        auto& reading = site == 0 ? latest.week : latest.month;
        ++reading.count;
        reading.close = bar.close;
    }
    void on_source_bar(const Bar&) override { seen.push_back(latest); }
    std::vector<Seen> seen;

private:
    Seen latest;
};

int failures = 0;

void expect(const char* row, const char* period, const Reading& got, int count, double close) {
    std::fprintf(stderr, "%s %s: expected count %d close %g, got count %d close %g\n",
                 row, period, count, close, got.count, got.close);
    if (got.count != count || got.close != close) {
        std::fprintf(stderr, "FAIL %s %s\n", row, period);
        ++failures;
    }
}

bool accepted(const char* row, const char* input, bool got) {
    std::fprintf(stderr, "%s %s: expected accepted, got %s\n", row, input,
                 got ? "accepted" : "rejected");
    if (!got)
        std::fprintf(stderr, "%s NOT COMPARED: expected %s accepted, got rejected\n", row, input);
    return got;
}

bool run_row(const char* row, bool with_calendar, bool with_finer) {
    std::vector<std::pair<std::int64_t, std::int64_t>> sessions;
    std::vector<Bar> chart, finer;
    // End the input on Thursday the 25th. Only the calendar knows Friday is closed.
    for (int d = 0; d <= 24; ++d) {
        if (d % 7 >= 5) continue;
        const auto open = first + d * day;
        sessions.emplace_back(open, open + 30 * minute);
        for (int slot = 0; slot < 2; ++slot) {
            const auto stamp = open + slot * 15 * minute;
            const bool final = d == 24 && slot == 1;
            // The last chart candle has two distinct prints and no final five-minute bar.
            const int prints = final ? 2 : 3;
            const double start = final ? 6.0 : 4.0;
            const double end = final ? 7.0 : 4.0;
            chart.push_back({start, end, start, end, static_cast<double>(prints), stamp});
            for (int i = 0; i < prints; ++i) {
                const double price = final ? start + i : start;
                finer.push_back({price, price, price, price, 1, stamp + i * 5 * minute});
            }
        }
    }
    sessions.emplace_back(first + 28 * day, first + 28 * day + 30 * minute);

    PeriodCloses script;
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("0900-0930:23456");
    if (with_calendar && !accepted(row, "calendar", script.set_symbol_calendar(sessions)))
        return false;
    if (with_finer) {
        const bool got = script.set_aux_security_feed(
            finer.data(), static_cast<int>(finer.size()), "5");
        if (!accepted(row, "finer feed", got)) return false;
    }
    script.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    std::fprintf(stderr, "%s: expected %zu chart bars and no error, got %zu and '%s'\n", row,
                 chart.size(), script.seen.size(), script.last_error().c_str());
    if (!script.last_error().empty() || script.seen.size() != chart.size()) {
        std::fprintf(stderr, "%s NOT COMPARED: expected %zu chart bars and no error,"
                     " got %zu and '%s'\n", row, chart.size(), script.seen.size(),
                     script.last_error().c_str());
        return false;
    }
    // Three Fridays have completed. The fourth week and the month both end
    // with the second print in Thursday's last slot if the calendar is installed.
    const Seen& prior = script.seen[chart.size() - 2];
    expect(row, "week before close", prior.week, 3, 4);
    expect(row, "month before close", prior.month, 0, 0);
    const Seen& last = script.seen.back();
    expect(row, "week at close", last.week, with_calendar ? 4 : 3, with_calendar ? 7 : 4);
    expect(row, "month at close", last.month, with_calendar ? 1 : 0, with_calendar ? 7 : 0);
    return true;
}

}  // namespace

int main() {
    if (!run_row("chart with calendar", true, false)
        || !run_row("finer with calendar", true, true)
        || !run_row("chart without calendar", false, false)
        || !run_row("finer without calendar", false, true)) return 1;
    return failures == 0 ? 0 : 1;
}
