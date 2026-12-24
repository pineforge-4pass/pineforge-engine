#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <string>
#include <vector>

// A request in the chart's own timeframe has the chart's bars, each with the time that it came
// with. time() steps from one to the next by these times, in the request as on the chart, also
// where the bars are stamped before their hours open. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr Stamp monday = 21368 * day;  // 3 July 2028, a Monday, 00:00 UTC

struct Chart {
    const char* name;
    const char* timeframe;
    const char* hours;
    Stamp stamp;                 // of a bar, in minutes from the midnight of its first date
    std::vector<int> dates;      // the first date of each bar, counted from that Monday
    int last_date, closes;       // its last date, counted from the first one, and the end of its hours
};

class Steps final : public source::PineStrategyHost {
public:
    struct Read {
        Stamp next, next_period, period_before, next_close;
    };
    std::map<Stamp, Read> on_chart, in_request;

    explicit Steps(const Chart& chart) : timeframe_(chart.timeframe) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(chart.hours);
    }

private:
    Read read(Stamp at) const {
        return {pine_time_offset(at, -1, "", "", "", 0, false), pine_time_offset(at, 0, "", "", "", -1, false),
                pine_time_offset(at, 0, "", "", "", 1, false), pine_time_offset(at, -1, "", "", "", 0, true)};
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, timeframe_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { in_request[bar.timestamp] = read(bar.timestamp); }
    void on_source_bar(const Bar& bar) override { on_chart[bar.timestamp] = read(bar.timestamp); }

    std::string timeframe_;
};

bool check(const Chart& chart) {
    std::vector<Bar> bars;
    for (const int date : chart.dates) bars.push_back({50, 50, 50, 50, 1, monday + date * day + chart.stamp * minute});
    Steps steps(chart);
    steps.run(bars.data(), static_cast<int>(bars.size()), chart.timeframe, chart.timeframe);
    // A request can leave its last bar open, and that one has no bar behind it.
    if (steps.last_run_status() != 0 || !steps.last_error().empty() || steps.on_chart.size() != bars.size()
        || steps.in_request.size() + 1 < bars.size()) {
        std::cerr << "NOT COMPARED " << chart.name << ": expected status 0, no error, " << bars.size()
                  << " bars and as many in the request or one less; got " << steps.last_run_status() << ", '"
                  << steps.last_error() << "', " << steps.on_chart.size() << " and " << steps.in_request.size() << '\n';
        return false;
    }
    bool ok = true;
    const auto compare = [&](const char* where, const std::map<Stamp, Steps::Read>& reads) {
        for (std::size_t i = 1; i + 1 < bars.size(); ++i) {
            const Stamp at = bars[i].timestamp, before = bars[i - 1].timestamp, next = bars[i + 1].timestamp;
            const Stamp next_close = monday + (chart.dates[i + 1] + chart.last_date) * day + chart.closes * minute;
            const auto found = reads.find(at);
            const auto got = found == reads.end() ? Steps::Read{} : found->second;
            const auto say = [&](const char* call, Stamp expected, Stamp answer) {
                if (answer == expected) return true;
                std::cerr << "FAIL " << chart.name << ", " << where << ", on the bar of " << at << ": " << call
                          << " expected " << expected << ", got " << answer << '\n';
                return false;
            };
            bool same = say("time(\"\", bars_back = -1)", next, got.next);
            same &= say("time(\"\", timeframe_bars_back = -1)", next, got.next_period);
            same &= say("time(\"\", timeframe_bars_back = 1)", before, got.period_before);
            same &= say("time_close(\"\", bars_back = -1)", next_close, got.next_close);
            if (same) continue;
            ok = false;  // The first wrong bar tells enough.
            break;
        }
    };
    compare("on the chart", steps.on_chart);
    compare("in the request", steps.in_request);
    return ok;
}
}  // namespace

int main() {
    const std::vector<int> weekdays{0, 1, 2, 3, 4, 7, 8, 9, 10, 11}, mondays{0, 7, 14, 21, 28};
    bool ok = check({"daily bars stamped at their opening", "1D", "0930-1600", 570, weekdays, 0, 960});
    ok &= check({"daily bars stamped at midnight", "1D", "0930-1600", 0, weekdays, 0, 960});
    ok &= check({"weekly bars stamped at midnight", "1W", "0930-1600", 0, mondays, 4, 960});
    return ok ? 0 : 1;
}
