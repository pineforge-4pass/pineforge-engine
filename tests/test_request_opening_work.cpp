#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/timezone.hpp"

#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// Where the bucket of a request opens is asked once for all the chart bars that
// begin in it: chart bars of five minutes ask no more often than chart bars of
// fifteen minutes over the same hours. And while an opening is said to stand,
// every later instant has it. An array of a longer time frame than its inputs
// asks for the hours and not for each input. The dates and prices are made up.

namespace {
using namespace pineforge;
using Scope = tz_util::ZoneRestoreScope;

constexpr std::int64_t minute = 60'000, day_ms = 1440 * minute;
constexpr std::int64_t monday = 1'898'812'800'000;  // 4 March 2030, 00:00 UTC
constexpr int opens = 9 * 60, closes = 15 * 60;     // from Monday to Friday

class Host final : public source::PineStrategyHost {
public:
    Host(const char* request, bool array) : request_(request), array_(array) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1500:23456");
    }

    std::uint64_t first = 0, last = 0;  // asked so far, as the first and the last chart bar begin
    std::size_t bars = 0;
    double volume = 0;  // of the completed buckets

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (array_) register_security_lower_tf_eval(0, request_, input_tf_);
        else register_security_eval(0, request_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) volume += bar.volume;
    }
    void on_source_bar(const Bar&) override {
        last = Scope::buckets_asked_for_test;
        if (!bars++) first = last;
    }

    const char* const request_;
    const bool array_;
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

std::optional<std::uint64_t> asked(const char* request, int chart_minutes, int finer_minutes = 1,
                                   bool array = false) {
    const auto chart = bars_of(chart_minutes), finer = bars_of(finer_minutes);
    Host host(request, array);
    const bool taken = host.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()),
                                                  std::to_string(finer_minutes));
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
    const auto five = asked("15", 60, 5, true), one = asked("15", 60, 1, true);
    const bool same = five && one && *one <= *five;
    if (five && one)
        (same ? std::cout : std::cerr) << (same ? "" : "FAIL ") << "an array of 15: asked " << *five
            << " times for inputs of five minutes, " << *one << " for inputs of one, expected no more\n";
    return ok && same;
}

struct Market {
    const char *zone, *session;
};
// Hours that differ by weekday: a short Friday, and a Monday whose evening is Friday's.
constexpr char short_friday[] = "0930-1600:2345|1000-1300:6";
constexpr char long_monday[] = "1830F-0315U1015-1430:3456|1830F3-0315F2U1015-1430:2";

// Every quarter of an hour over eleven days with a day off, a short day and, in
// New York, a change of the clock. `cut`: the hours end the bar of a cell that
// they cut, and what is left of the cell is a bar of its own.
bool right_answers(bool cut) {
    const Scope call;  // as within a run
    int wrong = 0, answers = 0;
    for (const auto& market : {Market{"UTC", "24x7"}, Market{"America/New_York", "0930-1600:23456"},
                               Market{"America/New_York", "1800-1700:23456"}, Market{"Europe/London", "0800-1630"},
                               Market{"America/New_York", "0930-1600:2345,1000-1300:6"},
                               Market{"America/New_York", short_friday}, Market{"America/New_York", long_monday},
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
            TimeframeAggregator request(timeframe, "5", market.zone, market.session);
            request.set_hours_end_bars(cut);
            std::int64_t open = 0, until = std::numeric_limits<std::int64_t>::min();
            for (auto at = monday + 2 * day_ms; at < monday + 13 * day_ms; at += 15 * minute) {
                if (at >= until) open = request.bucket_open_ms(at, until);
                const auto expected = request.bucket_open_ms(at);
                ++answers;
                if (open == expected) continue;
                if (++wrong <= 10)
                    std::cerr << "FAIL " << market.zone << ' ' << market.session << ' ' << timeframe << " at " << at
                              << (cut ? ", cut by the hours" : "") << ": expected " << expected << ", got " << open
                              << " until " << until << '\n';
            }
        }
    }
    std::cout << answers << " openings" << (cut ? ", cut by the hours, " : ", ") << wrong << " wrong\n";
    return answers && !wrong;
}

// An array asks of every input when its own bar ends, and where the bucket opens
// that holds the last instant of it. Every three minutes over eleven days in
// spring and in autumn, with a change of the clock in New York, Havana and
// London, on and off the inputs' own grid: the cells of both time frames give
// what the calendar gives.
bool right_cells() {
    const Scope call;
    int wrong = 0, answers = 0;
    bool kept_everywhere = true;
    for (const auto& market : {Market{"UTC", "24x7"}, Market{"America/New_York", "24x7"},
                               Market{"America/Havana", "24x7"}, Market{"America/New_York", "0930-1600:23456"},
                               Market{"America/New_York", "1800-1700:23456"}, Market{"Europe/London", "0800-1630"},
                               Market{"America/New_York", "0930-1600:2345,1000-1300:6"},
                               Market{"America/New_York", short_friday}, Market{"America/New_York", long_monday},
                               Market{"Asia/Taipei", "1500-0500,0845-1345:23456"},
                               Market{"Asia/Shanghai", "0930-1130S1300-1500"},
                               Market{"UTC", "0930-1200A0900E0920-1206U1300-1600E1300-1611"},
                               Market{"UTC", "0900-1100#20300308/0900-1130U1230-1530"}}) {
        int kept = 0;
        for (const auto from : {monday + 2 * day_ms, monday + 236 * day_ms + minute}) {
            for (const auto& [input, bucket] : {std::pair{1, 5}, std::pair{1, 60}, std::pair{5, 45},
                                                std::pair{15, 240}}) {
                const auto end_of = [&, seconds = input * 60](std::int64_t at, auto&... cells) {
                    return session_intraday_bucket_end_ms(at, seconds, market.zone, market.session, cells...);
                };
                const TimeframeAggregator request(std::to_string(bucket), std::to_string(input), market.zone,
                                                  market.session, native_calendar::as_written);
                internal::BarGrid own, buckets;
                for (auto at = from; at < from + 11 * day_ms; at += 3 * minute) {
                    const auto expected_end = end_of(at), expected = request.bucket_open_ms(expected_end - 1);
                    const bool known = own.holds(at);
                    const auto end = known ? own.at(at).close : end_of(at, own);
                    const bool placed = buckets.holds(end - 1);
                    const auto open = placed ? buckets.at(end - 1).open : request.bucket_open_ms(end - 1, buckets);
                    kept += known && placed;
                    ++answers;
                    if (end == expected_end && open == expected) continue;
                    if (++wrong <= 10)
                        std::cerr << "FAIL " << market.zone << ' ' << market.session << ' ' << input << " in " << bucket
                                  << " at " << at << ": expected " << expected_end << " and " << expected << ", got "
                                  << end << " and " << open << '\n';
                }
            }
        }
        // Hours that the calendar can't read keep no answer.
        if (kept || !native_calendar::parse_session(market.session, market.zone)) continue;
        std::cerr << "FAIL " << market.zone << ' ' << market.session << ": every input asks\n";
        kept_everywhere = false;
    }
    std::cout << answers << " inputs, " << wrong << " wrong\n";
    return answers && !wrong && kept_everywhere;
}
}  // namespace

int main() {
    const bool right = right_answers(false), right_cut = right_answers(true), cells = right_cells();
    return few_questions() && right && right_cut && cells ? 0 : 1;
}
