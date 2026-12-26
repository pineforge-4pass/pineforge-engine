// A file can stamp its bars of days, weeks or months on another date than the one on which they open, by the exchange's
// clock. Midnight in UTC is the evening before in New York. A script that asks for the weekday, the date or the clock
// of a bar has those of its stamp then, and the run says so once (docs/pages/report-schema.md,
// bars_stamped_on_another_date). The hours, the dates and the prices are made up.
#include <pineforge/pineforge.h>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <functional>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t kHour = 3'600'000, kDay = 24 * kHour, kMonday = 19730 * kDay;  // 8 January 2024
const char* const first_monday = "2024-01-08";

struct Market {
    const char *hours, *zone;
};
constexpr Market share{"0930-1600", "America/New_York"};
constexpr Market with_night{"1700-1600", "America/Chicago"};  // it opens on the evening before
// Read by themselves, these hours open a Monday on Friday's evening. A file can show Sunday's instead.
constexpr Market night_apart{"1900-0745,0830-1320", "America/Chicago"};
constexpr Market night_of_friday{"1500-0500,0845-1345", "Asia/Taipei"};

// Eight days without a weekend, or eight weeks. Each is stamped `hours` behind the midnight in UTC of its date, a week
// behind that of its Monday.
std::vector<Bar> rows_of(const std::string& timeframe, double hours) {
    std::vector<Bar> rows;
    for (int i = 0; i < 8; ++i) {
        const std::int64_t date = timeframe == "1W" ? 7 * i : i + i / 5 * 2;
        rows.push_back({100, 100, 100, 100, 1, kMonday + date * kDay + static_cast<std::int64_t>(hours * kHour)});
    }
    return rows;
}

// It asks the same on every bar.
struct Script final : source::PineStrategyHost {
    using Asks = std::function<int(const Script&)>;
    Script(const Market& market, Asks what) : asks(std::move(what)) {
        set_syminfo_session(market.hours);
        set_syminfo_timezone(market.zone);
    }
    void on_source_bar(const Bar&) override { answer = asks(*this); }
    std::int64_t stamp() const { return current_bar_.timestamp; }  // `time` in the script
    const std::string& zone() const { return syminfo_.timezone; }

    Asks asks;
    int answer = 0;
};

int weekday(const Script& script) { return pine_dayofweek(script.stamp(), script.zone()); }
int nothing(const Script&) { return 0; }
// The way out that the hint names: dayofweek(time_tradingday, 'UTC').
int weekday_of_trading_day(const Script& script) {
    return pine_dayofweek(script.pine_time_tradingday_calendar(script.stamp()), "UTC");
}

// Whether the run says it once, with this first day, or for null not at all.
bool said(Script& script, const std::string& name, const char* first_day) {
    const std::string code = R"("code":"bars_stamped_on_another_date")";
    const std::string whole = R"({"args":{"first_day":")" + std::string(first_day ? first_day : "")
        + R"(","hint":"by the exchange's clock the chart's bars are stamped on another date than the one on which)"
          R"( they open, so the weekday, the date, the hour and time in the script are not those of the opening.)"
          R"( Stamp each bar at its opening. On a chart of days time_tradingday names the right day all the same:)"
          R"_( dayofweek(time_tradingday, 'UTC')"},)_" + code + "}";
    const char* const text = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    const std::string all = text ? text : "no list";
    int times = 0;
    for (auto at = all.find(code); at != all.npos; at = all.find(code, at + 1)) ++times;
    if (text && (first_day ? times == 1 && all.find(whole) != all.npos : times == 0)) return true;
    std::cerr << "FAIL " << name << ": expected " << (first_day ? "once " + whole : "nothing of " + code) << ", got "
              << all << '\n';
    return false;
}

// Each run of the same handle says it anew.
bool over_history(const std::string& name, const Market& market, const std::vector<Bar>& rows, const char* input,
                  const char* chart, const Script::Asks& asks, const char* first_day) {
    Script script(market, asks);
    for (int run = 0; run < 2; ++run) {
        script.run(rows.data(), static_cast<int>(rows.size()), input, chart);
        if (script.last_run_status() != 0) {
            std::cerr << "NOT COMPARED " << name << ": " << script.last_error() << '\n';
            return false;
        }
        if (!said(script, name + (run ? ", once more" : ""), first_day)) return false;
    }
    return true;
}

bool of_ready_bars() {
    const struct {
        const char* name;
        const Market& market;
        const char* timeframe;
        double hours;  // of the stamp behind the midnight in UTC
        Script::Asks asks;
        const char* first_day;
    } rows[] = {
        {"a share's weeks, dates in UTC", share, "1W", 0, weekday, first_monday},
        {"a share's days at the exchange's midnight", share, "1D", 5, weekday, nullptr},
        {"a share's days at their openings", share, "1D", 14.5, weekday, nullptr},
        {"days with a night, at the exchange's midnight", with_night, "1D", 6, weekday, first_monday},
        {"days with a night, dates in UTC", with_night, "1D", 0, weekday, nullptr},
        {"days with a night, at their openings", with_night, "1D", -1, weekday, nullptr},
        {"weeks of a night apart, dates in UTC, on Sunday's evening", night_apart, "1W", 0, weekday, nullptr},
        {"weeks of a night apart, at the exchange's midnight", night_apart, "1W", 6, weekday, first_monday},
        {"weeks of a night apart, at their openings on Friday", night_of_friday, "1W", -65, weekday, nullptr},
        {"a script that asks for no clock", share, "1D", 0, nothing, nullptr},
        {"the weekday of the trading day", share, "1D", 0, weekday_of_trading_day, nullptr},
    };
    bool ok = true;
    for (const auto& row : rows)
        ok &= over_history(row.name, row.market, rows_of(row.timeframe, row.hours), row.timeframe, row.timeframe,
                           row.asks, row.first_day);
    return ok;
}

bool each_word_asks() {
    const struct {
        const char* name;
        int (*ask)(std::int64_t, const std::string&);
    } words[] = {{"dayofweek", pine_dayofweek}, {"dayofmonth", pine_dayofmonth}, {"month", pine_month},
                 {"year", pine_year}, {"weekofyear", pine_weekofyear}, {"hour", pine_hour},
                 {"minute", pine_minute}, {"second", pine_second}};
    bool ok = true;
    for (const auto& word : words)
        ok &= over_history(word.name, share, rows_of("1D", 0), "1D", "1D",
                           [&](const Script& script) { return word.ask(script.stamp(), script.zone()); }, first_monday);
    return ok;
}

// The run stamps these bars itself, each at its opening.
bool joined_bars_are_right() {
    std::vector<Bar> hours;
    for (const Bar& day : rows_of("1D", 14.5))
        for (int hour = 0; hour < 7; ++hour) {
            hours.push_back(day);
            hours.back().timestamp += hour * kHour;
        }
    const bool days = over_history("days made from hours", share, hours, "60", "1D", weekday, nullptr);
    return over_history("weeks made from days, dates in UTC", share, rows_of("1D", 0), "1D", "1W", weekday, nullptr)
        && days;
}

bool a_live_run() {
    const auto rows = rows_of("1D", 0);
    Script script(share, weekday);
    if (!script.stream_begin(rows.data(), 7, "1D", "1D")) {
        std::cerr << "NOT COMPARED a live run: " << script.last_error() << '\n';
        return false;
    }
    if (!said(script, "a live run behind its warmup", first_monday)) return false;
    if (!script.stream_push_bar(rows[7])) {
        std::cerr << "NOT COMPARED a live bar: " << script.last_error() << '\n';
        return false;
    }
    return said(script, "a live run behind its next bar", first_monday);
}
}  // namespace

int main() {
    bool ok = each_word_asks();
    ok &= of_ready_bars();
    ok &= joined_bars_are_right();
    ok &= a_live_run();
    return ok ? 0 : 1;
}
