#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/timezone.hpp"

#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// A symbol that trades around the clock closes bars while the chart's hours are shut. A bar of
// the chart can have been due before that, and then the request's value comes late, which the
// run counts for a warning. It looks for such a bar once in each pause of the chart and not at
// each of the symbol's bars: with bars of five minutes a run looks the calendar up no more often
// than with bars of an hour. So it is with whole days on the chart, and where no bar came in the
// last hour of each day. The dates and prices are made up.

namespace {
using namespace pineforge;
using Scope = tz_util::ZoneRestoreScope;

constexpr std::int64_t minute = 60'000, day_ms = 1440 * minute;
constexpr std::int64_t monday = 1'904'256'000'000;  // 6 May 2030, 00:00 UTC
constexpr const char* symbol = "TEST:CLOCK";

class Host final : public source::PineStrategyHost {
public:
    explicit Host(std::string timeframe) : timeframe_(std::move(timeframe)) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }
    int read = 0;  // bars of the symbol

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, symbol, timeframe_, input_tf_, false, false, false);
    }
    void evaluate_security(int, const Bar&, bool) override { ++read; }
    void on_source_bar(const Bar&) override {}

    const std::string timeframe_;
};

struct Played {
    std::int64_t lookups;
    int read;
};
// The chart has a bar for each hour from nine o'clock to `last`, from Monday to Friday. Each run has dates of its own,
// a year behind those of the one before: it would find days that another has looked up.
std::optional<Played> play(int weeks, int last, int width) {
    static int runs = 0;
    const auto first = monday + 364 * day_ms * runs++;
    std::vector<Bar> chart, bars;
    std::vector<std::int64_t> closes;
    for (int date = 0; date < weeks * 7; ++date)
        for (int hour = 9; hour < last && date % 7 < 5; ++hour)
            chart.push_back({10, 10, 10, 10, 1, first + date * day_ms + hour * 60 * minute});
    for (auto open = first; open < first + weeks * 7 * day_ms; open += width * minute) {
        bars.push_back({10, 10, 10, 10, 1, open});
        closes.push_back(open + width * minute);
    }
    const auto timeframe = std::to_string(width);
    Host host(timeframe);
    if (!host.set_symbol_facts(symbol, "timezone", "UTC") || !host.set_symbol_facts(symbol, "session", "24x7")
        || !host.set_symbol_feed(symbol, timeframe, bars.data(), closes.data(), static_cast<int>(bars.size()))) {
        std::cerr << "NOT COMPARED: refused, " << host.last_error() << '\n';
        return std::nullopt;
    }
    const auto before = Scope::calendar_lookups_for_test;
    host.run(chart.data(), static_cast<int>(chart.size()), "60", "60");
    if (host.last_run_status() == 0 && host.last_error().empty())
        return Played{static_cast<std::int64_t>(Scope::calendar_lookups_for_test - before), host.read};
    std::cerr << "NOT COMPARED: expected no error, got '" << host.last_error() << "'\n";
    return std::nullopt;
}

bool check(int last) {
    std::int64_t more[2];
    int read[2];
    for (const int width : {60, 5}) {
        const auto two = play(2, last, width), four = play(4, last, width);
        if (!two || !four) return false;
        more[width == 5] = four->lookups - two->lookups;
        read[width == 5] = four->read;
    }
    // Everything up to the end of the last Friday's last bar.
    const int hours = 4 * 168 - 3 * 24 + last;
    const bool ok = more[1] <= more[0] && read[0] == hours && read[1] == 12 * hours;
    (ok ? std::cout : std::cerr)
        << (ok ? "" : "FAIL ") << "the chart's days end at " << last << " o'clock: calendars looked up in two more weeks: "
        << more[0] << " with bars of an hour, " << more[1] << " with bars of five minutes, expected no more; bars read "
        << read[0] << " and " << read[1] << ", expected " << hours << " and " << 12 * hours << '\n';
    return ok;
}
}  // namespace

int main() {
    const bool whole_days = check(15), without_last_hour = check(14);
    return whole_days && without_last_hour ? 0 : 1;
}
