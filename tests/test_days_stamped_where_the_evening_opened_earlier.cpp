#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// The evening opens at 18:00 today, and that is what the run is told. When these bars were made it opened at 17:30,
// which the hours call a pause. The exchange stamps each day where its evening opened, and Monday's on Friday. Such a
// day counts for the evening behind its stamp. So a chart bar shows a week or a month from the bar on with which its
// last day is over, and never one that still goes on: made of the days themselves, from a file that stamps it as its
// first day, and from one that stamps it with its first date.
//
// The hours, the dates and the prices are made up. The data begin on Monday, 2 June 2031, with a week and a month. The
// k-th day closes at k, and each week or month on file closes a quarter above its last day.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

const std::string hours = "1800-0500,0900-1500";
constexpr int earlier = 17 * 60 + 30, today = 18 * 60;
constexpr int last_date = 137;  // Friday, 17 October

constexpr Stamp day_of(int date) { return native_calendar::native_civil_days(2031, 6, 2) + date; }
constexpr int weekday(int date) { return (date + 7) % 7; }  // 0 is a Monday
int month_of(int date) { return native_calendar::native_civil_date(day_of(date)).month; }
int written(int date) {
    const auto civil = native_calendar::native_civil_date(day_of(date));
    return civil.year * 10000 + civil.month * 100 + civil.day;
}

struct Scene {
    std::string name;
    std::vector<int> off;  // days off that the run is told by name
    int today_from;        // from this date on the evening opens at 18:00
};
enum class Files { none, as_first_day, by_date };

struct Script final : source::PineStrategyHost {
    double week = 0, month = 0;  // the closes that the script reads, 0 for none
    struct Read {
        double close, week, month;
    };
    std::vector<Read> reads;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, false, false);
        register_security_eval(1, "M", input_tf_, false, false);
    }
    void evaluate_security(int request, const Bar& bar, bool complete) override {
        if (complete) (request ? month : week) = bar.close;
    }
    void on_source_bar(const Bar& bar) override { reads.push_back({bar.close, week, month}); }
};

bool check(const Scene& scene, Files files) {
    // Beside a file that writes dates alone the week ahead of a Friday off comes a bar late with today's stamps, too.
    const auto off = [&](int date) {
        return std::find(scene.off.begin(), scene.off.end(), date) != scene.off.end()
            && !(files == Files::by_date && weekday(date) == 4);
    };
    const auto trades = [&](int date) { return weekday(date) < 5 && !off(date); };
    const auto beside = [&](int date, int step) {
        do date += step;
        while (!trades(date));
        return date;
    };
    const auto week_of = [](int date) { return date - weekday(date); };
    std::vector<Bar> rows, weeks, months;
    std::vector<int> dates;
    std::vector<Script::Read> right;
    const double above = files == Files::none ? 0 : 0.25;
    Script::Read over{0, 0, 0};
    for (int date = 0; date <= last_date; ++date) {
        if (!trades(date)) continue;
        const auto price = static_cast<double>(rows.size() + 1);
        const int before = beside(date, -1), behind = beside(date, 1);
        rows.push_back({price, price, price, price, 1,
                        (day_of(before) * 1440 + (date < scene.today_from ? earlier : today)) * 60'000});
        dates.push_back(date);
        const auto on_file = [&](std::vector<Bar>& file, bool first, int first_date) {
            if (first) {
                file.push_back(rows.back());
                if (files == Files::by_date) file.back().timestamp = day_of(first_date) * 86'400'000;
            }
            file.back().high = file.back().close = price + above;
        };
        on_file(weeks, week_of(before) != week_of(date), week_of(date));
        on_file(months, month_of(before) != month_of(date),
                date - native_calendar::native_civil_date(day_of(date)).day + 1);
        if (week_of(behind) != week_of(date)) over.week = price + above;
        if (month_of(behind) != month_of(date)) over.month = price + above;
        right.push_back(over);
    }
    Script script;
    script.set_syminfo_type("futures");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session(hours);
    bool ready = true;
    for (const int date : scene.off)
        if (off(date)) ready = script.add_session_holiday(written(date)) && ready;
    if (files != Files::none)
        ready = script.set_native_security_feed("W", weeks.data(), static_cast<int>(weeks.size()))
            && script.set_native_security_feed("M", months.data(), static_cast<int>(months.size())) && ready;
    script.run(rows.data(), static_cast<int>(rows.size()), "D", "D");
    const auto name = scene.name
        + (files == Files::none ? ", no file" : files == Files::by_date ? ", files by date" : ", files as the days");
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << rows.size() << " chart bars, got "
                  << script.reads.size() << ", error '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto compare = [&](const char* unit, double Script::Read::*value) {
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const double expected = right[i].*value, got = script.reads[i].*value;
            if (got == expected) continue;
            std::cerr << "FAIL [" << name << "] on the chart bar of " << written(dates[i]) << ": expected the " << unit
                      << "'s close " << expected << ", got " << got << '\n';
            ok = false;
            return;
        }
    };
    compare("week", &Script::Read::week);
    compare("month", &Script::Read::month);
    return ok;
}
}  // namespace

int main() {
    // A Wednesday, a Friday and a Monday. The Monday behind that Friday is stamped on Thursday's evening.
    const std::vector<int> off{16, 32, 49};
    constexpr int august = 60, middle_of_august = 73;  // the first is a Friday
    const std::vector<Scene> scenes{
        {"no day off", {}, middle_of_august},
        {"days off", off, middle_of_august},
        {"days off, today's evening from the first of a month on", off, august},
    };
    bool ok = true;
    for (const auto& scene : scenes)
        for (const auto files : {Files::none, Files::as_first_day, Files::by_date}) ok &= check(scene, files);
    return ok ? 0 : 1;
}
