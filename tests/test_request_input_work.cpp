#include <pineforge/native_host.hpp>

#include "../src/timezone.hpp"

#include <cstdint>
#include <iostream>
#include <optional>
#include <string>

// What a bar costs that feeds a request on a symbol with a list of trading
// days: the day is looked up once, and no time frame is read from its text
// again. A request over several days reads none again without a list either.
// The dates and the prices are made up.

namespace {
using namespace pineforge;
using Scope = tz_util::ZoneRestoreScope;

constexpr std::int64_t minute = 60'000, day_ms = 1440 * minute;
constexpr std::int64_t monday = 1'898'812'800'000;  // 4 March 2030, 00:00 UTC
constexpr int bars_a_day = 360;                     // one a minute, from 09:00 to 15:00

struct Host final : NativeStrategyHost {
    using BacktestEngine::aggregate_request_input;
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

struct Work {
    std::uint64_t texts = 0, searches = 0;
    int bars = 0, completed = 0;
};

// The days from Monday to Friday, all of them on the list.
SessionDates listed(int weeks) {
    SessionDates days;
    for (int date = 0; date < weeks * 7; ++date) {
        if (date % 7 > 4) continue;
        const auto open = monday + date * day_ms + 9 * 60 * minute;
        days.emplace_back(open, open + bars_a_day * minute);
    }
    return days;
}

struct Request {
    const char* timeframe;
    int completed;       // in a week
    std::uint64_t read;  // texts read for the first bar; one in days or weeks has read them before
    bool listed = true;  // the symbol has a list of its days
};

Work feed(const Request& asked, int weeks) {
    const std::string target = asked.timeframe, input = "1", zone = "UTC", session = "0900-1500:23456";
    const auto days = listed(weeks);
    Host host;
    const Scope call;  // as within a run
    TimeframeAggregator request(target, input, zone, session);
    const auto list = asked.listed ? days : SessionDates{};
    const auto texts = Scope::timeframes_read_for_test, searches = Scope::days_searched_for_test;
    Work work;
    for (std::size_t i = 0; i < days.size(); ++i) {
        for (auto at = days[i].first; at < days[i].second; at += minute) {
            std::optional<std::int64_t> next;
            if (at + minute < days[i].second) next = at + minute;
            else if (i + 1 < days.size()) next = days[i + 1].first;
            const auto got = host.aggregate_request_input(request, {10, 11, 9, 10, 1, at}, input, target, next,
                                                          std::nullopt, true, list, zone, session);
            ++work.bars;
            work.completed += got.is_complete;
        }
    }
    work.texts = Scope::timeframes_read_for_test - texts;
    work.searches = Scope::days_searched_for_test - searches;
    return work;
}
}  // namespace

int main() {
    bool ok = true;
    // Seven days counted from 1 January 2030 end on a Monday in these weeks.
    for (const auto& request : {Request{"60", 30, 2}, Request{"D", 5, 0}, Request{"W", 1, 0},
                                Request{"7D", 1, 0, false}}) {
        for (const int weeks : {1, 4}) {
            const auto work = feed(request, weeks);
            const int bars = weeks * 5 * bars_a_day;
            const auto searches = static_cast<std::uint64_t>(request.listed ? bars : 0);
            std::cout << request.timeframe << ": " << work.bars << " bars, " << work.completed << " completed, "
                      << work.texts << " texts read, " << work.searches << " searches\n";
            if (work.bars != bars || work.completed != weeks * request.completed) {
                std::cerr << "NOT COMPARED " << request.timeframe << ": expected " << bars << " bars and "
                          << weeks * request.completed << " completed\n";
                ok = false;
            } else if (work.texts != request.read || work.searches != searches) {
                std::cerr << "FAIL " << request.timeframe << ": expected " << request.read
                          << " texts read and " << searches << " searches\n";
                ok = false;
            }
        }
    }
    return ok ? 0 : 1;
}
