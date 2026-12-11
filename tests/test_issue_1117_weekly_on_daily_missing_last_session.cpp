// Not measured on TradingView: invented bars; the expected values follow the rule stated in #1117.
// request.security on a daily chart: read close[1] in the confirmed weekly context.
#include <pineforge/na.hpp>
#include <pineforge/series.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t minute = 60'000;
constexpr std::int64_t day = 1440 * minute;
// Sunday evening labels Monday's session. Day zero of the Unix calendar is Thursday.
constexpr auto first = (3 + 3000 * 7) * day + 17 * 60 * minute;

struct Read {
    std::int64_t stamp;
    int weeks;
    double previous;
};

struct Weekly final : source::PineStrategyHost {
    Series<double> closes{2};
    int weeks = 0;
    std::vector<Read> reads;

    Weekly() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("1800-1700");
        set_syminfo_metadata("day_starts_before_first_trade", 1.0);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) {
            closes.push(bar.close);
            ++weeks;
        }
    }
    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, weeks, closes[1]});
    }
};

bool run(int short_week) {
    std::vector<Bar> chart, quarters;
    for (int w = 0; w < 3; ++w) {
        for (int d = 0; d < 5; ++d) {
            if (w == short_week && d == 4) continue;
            const auto stamp = first + (7 * w + d) * day;
            const double close = 31 + 10 * w + d;
            chart.push_back({close, close, close, close, 2, stamp});
            for (const int offset : {60, 1425}) {
                quarters.push_back({close, close, close, close, 1, stamp + offset * minute});
            }
        }
    }

    Weekly host;
    if (!host.set_aux_security_feed(quarters.data(), static_cast<int>(quarters.size()), "15")) {
        std::fprintf(stderr, "NOT COMPARED short week %d: expected feed accepted, got refused: %s\n",
                     short_week, host.last_error().c_str());
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
    if (!host.last_error().empty() || host.reads.size() != chart.size()) {
        std::fprintf(stderr, "NOT COMPARED short week %d: expected %zu reads and no error, "
                     "got %zu reads, error '%s'\n", short_week, chart.size(), host.reads.size(),
                     host.last_error().c_str());
        return false;
    }
    int weeks = 0;
    double last = na<double>(), previous = na<double>();
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto& read = host.reads[i];
        if (read.stamp != chart[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED short week %d bar %zu: expected %lld, got %lld\n",
                         short_week, i, static_cast<long long>(chart[i].timestamp),
                         static_cast<long long>(read.stamp));
            return false;
        }
        const int d = static_cast<int>((read.stamp - first) / day);
        // A full week closes on Friday. With Friday missing, Monday confirms Thursday's
        // close. Monday's own price belongs to the next week.
        if (d % 7 == 4 || d == 7 * (short_week + 1)) {
            previous = last;
            last = d % 7 == 4 ? chart[i].close : chart[i - 1].close;
            ++weeks;
        }
        const bool same = (is_na(previous) && is_na(read.previous)) || previous == read.previous;
        std::fprintf(stderr, "short week %d day %d: weeks %d expected %d, prev %g expected %g\n",
                     short_week, d, read.weeks, weeks, read.previous, previous);
        assert(read.weeks == weeks && same);
    }
    return true;
}

}  // namespace

int main() {
    return run(0) && run(1) ? 0 : 1;
}
