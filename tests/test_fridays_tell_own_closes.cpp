#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// Hours such as 1700-1700 leave no close between two days, so a daily bar stamped at 17:00 can be that of the day
// which ends there or of the one which opens. "A file with a bar stamped at Friday's close stamps each day where it
// ends, also [...] beside `1700-1700`" (docs/pages/mtf.md), for from Monday to Friday no day opens then. So it is, too,
// where a Saturday trades that nobody has told the run of: beside the Fridays its own bar tells nothing. But where
// the run is told of a Saturday that trades, one does, and in a market of seven days there is one each time. "A live
// run goes by the history with which it begins", also when a Friday's bar comes later. If it takes the stamps for
// openings, that bar opens where no day does, and the run stops at it or at the next one and says so. Each file is run
// beside the same days stamped at their openings, and both have to show the same: `time_close` is the close of the
// bar's own day, and the weeks hold the same days, with lookahead and without. No finer bars are there whose prices
// could tell more. The dates are made up, and each day trades at its number in the file.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// Date 0 is Monday, 7 January 2030. A day closes at 17:00 of its date and opens a day before that.
constexpr std::int64_t first_date = native_calendar::native_civil_days(2030, 1, 7);
constexpr Stamp closes(int date) { return ((first_date + date) * 1440 + 1020) * 60'000; }
constexpr Stamp opens(int date) { return closes(date - 1); }

enum class Told { nothing, dates, list };
struct Scene {
    std::string name;
    const char* hours;
    std::vector<int> dates;     // on which the days of the file end
    Told told = Told::nothing;  // how the run knows of a Saturday that trades and of a Monday off
    std::size_t known = 0;      // so many of the bars are there when the run begins, the others come live. Zero: all
    bool day_late = false;      // the run takes each close for the opening of the next day
    bool every_day = false;     // whether the hours trade at the weekend, too
};

// The date of the day for which the run takes a bar that is stamped at the close of `date`.
int read_as(const Scene& scene, int date) {
    if (!scene.day_late) return date;
    do ++date;
    while (!scene.every_day && date % 7 > 4);
    return date;
}

struct Script final : source::PineStrategyHost {
    struct Read {
        Stamp closes;
        std::string weeks;
    };
    std::vector<Read> reads;
    bool told = true;

    explicit Script(const Scene& scene) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(scene.hours);
        if (scene.told == Told::dates)
            told = add_session_correction(20300112, "1700-1700") && add_session_holiday(20300114);
        if (scene.told == Told::list) {
            SessionDates days;
            for (const int date : scene.dates) days.emplace_back(opens(date), closes(date));
            told = set_symbol_calendar(days);
        }
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "W", input_tf_, false, false);
        register_security_eval(1, "W", input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1) weeks_[id] = bar;
    }
    void on_source_bar(const Bar&) override {
        reads.push_back({chart_time_close(), days_of(weeks_[0]) + ", with lookahead " + days_of(weeks_[1])});
    }
    // The numbers of the first and the last day of a week.
    static std::string days_of(const Bar& week) {
        if (week.volume <= 0) return "nothing";
        return std::to_string(static_cast<int>(week.open)) + '-' + std::to_string(static_cast<int>(week.close));
    }

    Bar weeks_[2]{};
};

std::vector<Script::Read> run(const Scene& scene, bool at_openings, bool& ok) {
    std::vector<Bar> bars;
    for (const int date : scene.dates) {
        const auto k = static_cast<double>(bars.size() + 1);
        bars.push_back({k, k, k, k, 1, at_openings ? opens(read_as(scene, date)) : closes(date)});
    }
    Script script(scene);
    const auto known = static_cast<int>(scene.known ? scene.known : bars.size());
    if (!scene.known) script.run(bars.data(), known, "1D", "1D");
    else if (script.stream_begin(bars.data(), known, "1D", "1D"))
        for (std::size_t i = scene.known; i < bars.size(); ++i)
            if (!script.stream_push_bar(bars[i])) break;
    // Of the closes that come live the first one is a Friday's, and there or behind it the run stops with an error.
    const bool stops = scene.known && !at_openings;
    const auto seen = script.reads.size();
    const bool right = stops ? !script.last_error().empty() && scene.known <= seen && seen <= scene.known + 1
                             : script.last_error().empty() && seen == bars.size();
    if (!script.told || !right) {
        ok = false;
        std::cerr << "NOT COMPARED [" << scene.name << ", stamped at the " << (at_openings ? "openings" : "closes")
                  << "]: expected " << (stops ? scene.known : bars.size()) << " bars and "
                  << (stops ? "an error at the next one or behind it" : "no error") << ", got " << seen << ", '"
                  << script.last_error() << "'\n";
    }
    script.reads.resize(stops ? scene.known : bars.size());
    return script.reads;
}

bool check(const Scene& scene) {
    bool ok = true;
    const auto closed = run(scene, false, ok), opened = run(scene, true, ok);
    if (!ok) return false;
    for (std::size_t i = 0; i < closed.size(); ++i) {
        const Stamp want = closes(read_as(scene, scene.dates[i]));
        for (const auto* const read : {&closed[i], &opened[i]}) {
            if (read->closes == want) continue;
            std::cerr << "FAIL [" << scene.name << ", stamped at the " << (read == &opened[i] ? "openings" : "closes")
                      << "] on bar " << i + 1 << ": expected time_close " << want << ", got " << read->closes << '\n';
            return false;
        }
        if (closed[i].weeks == opened[i].weeks) continue;
        std::cerr << "FAIL [" << scene.name << "] on bar " << i + 1 << ": expected the week " << opened[i].weeks
                  << " as from the openings, got " << closed[i].weeks << '\n';
        return false;
    }
    return true;
}

// A file of a market that is open round the clock on seven days, stamped at 17:00 each day.
bool untouched(const char* hours) {
    std::vector<Bar> bars;
    for (int date = 0; date < 21; ++date) bars.push_back({1, 1, 1, 1, 1, closes(date)});
    const auto read = internal::row_stamps(bars.data(), bars.size(), CalendarPeriod::DAY, "UTC", hours);
    if (read == internal::RowStamps::plain) return true;
    std::cerr << "FAIL [" << hours << ", every day stamped at 17:00]: expected each stamp to be an opening\n";
    return false;
}
}  // namespace

int main() {
    const std::vector<int> weeks{0, 1, 2, 3, 4, 7, 8, 9, 10, 11, 14, 15, 16, 17, 18, 21};
    // From Tuesday to a Saturday that trades. The Monday behind it is off, so no bar is stamped on the Sunday.
    const std::vector<int> saturday{1, 2, 3, 4, 5, 8, 9, 10, 11};
    const std::vector<int> untold{0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 11, 14};
    std::vector<int> every_day;
    for (int date = 0; date < 21; ++date) every_day.push_back(date);

    bool ok = true;
    for (const char* const hours : {"1700-1700", "1700-1700:23456"}) {
        const std::string name = hours;
        ok &= check({name + ", three weeks", hours, weeks});
        ok &= check({name + ", a Saturday told by its date", hours, saturday, Told::dates});
        ok &= check({name + ", a Saturday told by the list", hours, saturday, Told::list});
        ok &= check({name + ", a Saturday that nobody told", hours, untold});
        // Up to Thursday nothing tells that these are closes, and a run keeps what it has read then.
        ok &= check({name + ", live from Friday on", hours, weeks, Told::nothing, 4, true});
    }
    ok &= check({"1700-1700:1234567, every day", "1700-1700:1234567", every_day, Told::nothing, 0, true, true});
    ok &= untouched("1700-1700:1234567");
    ok &= untouched("24x7");
    return ok ? 0 : 1;
}
