#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/timezone.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

// Where the bucket of a request opens is asked once for all the chart bars that
// begin in it: chart bars of five minutes ask no more often than chart bars of
// fifteen minutes over the same hours. And while an opening is said to stand,
// every later instant has it. The dates and prices are made up.

namespace {
using namespace pineforge;
using Scope = tz_util::ZoneRestoreScope;

constexpr std::int64_t minute = 60'000, day_ms = 1440 * minute;
constexpr std::int64_t monday = 1'898'812'800'000;  // 4 March 2030, 00:00 UTC
constexpr int opens = 9 * 60, closes = 15 * 60;     // from Monday to Friday

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const char* request) : request_(request) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }

    std::uint64_t first = 0, last = 0;  // asked so far, as the first and the last chart bar begin
    std::size_t bars = 0;
    double volume = 0;  // of the completed buckets

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, request_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) volume += bar.volume;
    }
    void on_source_bar(const Bar&) override {
        last = Scope::buckets_asked_for_test;
        if (!bars++) first = last;
    }

    const char* const request_;
};

std::vector<Bar> bars_of(int minutes) {
    std::vector<Bar> bars;
    for (int date = 0; date < 14; ++date) {
        if (date % 7 > 4) continue;
        for (int time = opens; time < closes; time += minutes)
            bars.push_back({100, 100, 100, 100, 1, monday + date * day_ms + time * minute});
    }
    return bars;
}

std::optional<std::uint64_t> asked(const char* request, int chart_minutes) {
    const auto chart = bars_of(chart_minutes), finer = bars_of(1);
    Host host(request);
    const bool taken = host.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "1");
    const auto timeframe = std::to_string(chart_minutes);
    if (taken) host.run(chart.data(), static_cast<int>(chart.size()), timeframe, timeframe);
    if (!taken || host.last_run_status() != 0 || !host.last_error().empty() || host.bars != chart.size()
        || host.volume <= 0) {
        std::cerr << "NOT COMPARED " << request << " on bars of " << chart_minutes << ": expected " << chart.size()
                  << " bars and no error, got " << host.bars << " and a volume of " << host.volume << ", '"
                  << host.last_error() << "'\n";
        return std::nullopt;
    }
    return host.last - host.first;
}

bool few_questions() {
    bool ok = true;
    for (const char* request : {"60", "240", "D", "W"}) {
        const auto fifteen = asked(request, 15), five = asked(request, 5);
        const bool same = fifteen && five && *five <= *fifteen;
        if (fifteen && five)
            (same ? std::cout : std::cerr) << (same ? "" : "FAIL ") << request << ": asked " << *fifteen
                << " times on bars of fifteen minutes, " << *five << " on bars of five, expected no more\n";
        ok = ok && same;
    }
    return ok;
}

struct Market {
    const char *zone, *session;
};

// Every quarter of an hour over eleven days with a day off, a short day and, in
// New York, a change of the clock.
bool right_answers() {
    const Scope call;  // as within a run
    int wrong = 0, answers = 0;
    for (const auto& market : {Market{"UTC", "24x7"}, Market{"America/New_York", "0930-1600:23456"},
                               Market{"America/New_York", "1800-1700:23456"}, Market{"Europe/London", "0800-1630"},
                               Market{"America/New_York", "0930-1600:2345,1000-1300:6"},
                               Market{"Asia/Taipei", "1500-0500,0845-1345:23456"}}) {
        SymInfo symbol;
        symbol.timezone = market.zone;
        symbol.session = market.session;
        if (std::string(market.session) != "24x7") {
            symbol.session_holidays.push_back(20300307);
            symbol.session_corrections.emplace_back(20300313, "1000-1200");
        }
        const internal::TradingCalendarScope dates(nullptr, nullptr, &symbol);
        for (const char* timeframe : {"45", "60", "240", "D", "W", "M"}) {
            const TimeframeAggregator request(timeframe, "5", market.zone, market.session);
            std::int64_t open = 0, until = std::numeric_limits<std::int64_t>::min();
            for (auto at = monday + 2 * day_ms; at < monday + 13 * day_ms; at += 15 * minute) {
                if (at >= until) open = request.bucket_open_ms(at, until);
                const auto expected = request.bucket_open_ms(at);
                ++answers;
                if (open == expected) continue;
                if (++wrong <= 10)
                    std::cerr << "FAIL " << market.zone << ' ' << market.session << ' ' << timeframe << " at " << at
                              << ": expected " << expected << ", got " << open << " until " << until << '\n';
            }
        }
    }
    std::cout << answers << " openings, " << wrong << " wrong\n";
    return answers && !wrong;
}
}  // namespace

int main() {
    const bool right = right_answers();
    return few_questions() && right ? 0 : 1;
}
