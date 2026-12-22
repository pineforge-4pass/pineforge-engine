#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/timezone.hpp"

#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// A request on a finer feed asks the calendar at the edges of a stretch. The bars
// between them join its bucket and ask nothing: one-minute bars need no more
// questions than five-minute bars of the same hours, whether or not the symbol has
// a list of trading days. The dates and prices are made up.

namespace {
using namespace pineforge;
using Scope = tz_util::ZoneRestoreScope;

constexpr std::int64_t minute = 60'000, day_ms = 1440 * minute;
constexpr std::int64_t monday = 1'898'812'800'000;  // 4 March 2030, 00:00 UTC
constexpr int opens = 9 * 60, closes = 15 * 60;     // from Monday to Friday
constexpr int weeks = 2;

struct Asked {
    std::uint64_t texts = 0, searches = 0, lookups = 0;
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const char* request) : request_(request) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }

    std::vector<Asked> asked;  // so far, as each bar of the chart begins its calculation
    int completed = 0;
    double volume = 0;         // of the completed buckets

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, request_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (!complete) return;
        ++completed;
        volume += bar.volume;
    }
    void on_source_bar(const Bar&) override {
        asked.push_back({Scope::timeframes_read_for_test, Scope::days_searched_for_test,
                         Scope::calendar_lookups_for_test});
    }

    const char* const request_;
};

template<class Visit>
void each_day(int count, const Visit& visit) {
    for (int date = 0; date < count * 7; ++date)
        if (date % 7 < 5) visit(monday + date * day_ms);
}

std::vector<Bar> bars_of(int minutes) {
    std::vector<Bar> bars;
    each_day(weeks, [&](std::int64_t midnight) {
        for (int time = opens; time < closes; time += minutes)
            bars.push_back({100, 100, 100, 100, 1, midnight + time * minute});
    });
    return bars;
}

struct Request {
    const char* timeframe;
    int completed;       // in a week
    bool listed = true;  // the symbol has a list of its days
};

// What the hours from the first to the last bar of the chart ask, with finer bars of `minutes`.
std::optional<Asked> run(const Request& request, int minutes) {
    const auto chart = bars_of(60), finer = bars_of(minutes);
    // The list goes on after the last bar: a week that ends it has no known end.
    SessionDates days;
    each_day(weeks + 1, [&](std::int64_t midnight) {
        days.emplace_back(midnight + opens * minute, midnight + closes * minute);
    });
    Host host(request.timeframe);
    const bool taken = (!request.listed || host.set_symbol_calendar(days))
        && host.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), std::to_string(minutes));
    if (taken) host.run(chart.data(), static_cast<int>(chart.size()), "60", "60");
    if (!taken || host.last_run_status() != 0 || !host.last_error().empty() || host.asked.size() != chart.size()
        || host.completed != weeks * request.completed || host.volume != static_cast<double>(finer.size())) {
        std::cerr << "NOT COMPARED " << request.timeframe << " from bars of " << minutes << ": expected "
                  << chart.size() << " bars, " << weeks * request.completed << " completed with a volume of "
                  << finer.size() << " and no error, got " << host.asked.size() << " bars, " << host.completed
                  << " completed with " << host.volume << ", '" << host.last_error() << "'\n";
        return std::nullopt;
    }
    const auto &first = host.asked.front(), &last = host.asked.back();
    return Asked{last.texts - first.texts, last.searches - first.searches, last.lookups - first.lookups};
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& request : {Request{"120", 15}, Request{"240", 10}, Request{"1440", 5}, Request{"D", 5},
             Request{"W", 1}, Request{"120", 15, false}, Request{"240", 10, false}, Request{"1440", 5, false},
             Request{"D", 5, false}, Request{"W", 1, false}}) {
        const auto five = run(request, 5), one = run(request, 1);
        if (!five || !one) {
            ok = false;
            continue;
        }
        const bool same = one->texts <= five->texts && one->searches <= five->searches
            && one->lookups <= five->lookups;
        (same ? std::cout : std::cerr)
            << (same ? "" : "FAIL ") << request.timeframe << (request.listed ? "" : ", no list")
            << ": texts read, days searched and calendars looked up: "
            << five->texts << ", " << five->searches << ", " << five->lookups << " with bars of five minutes, "
            << one->texts << ", " << one->searches << ", " << one->lookups << " with bars of one, expected no more\n";
        ok = ok && same;
    }
    return ok ? 0 : 1;
}
