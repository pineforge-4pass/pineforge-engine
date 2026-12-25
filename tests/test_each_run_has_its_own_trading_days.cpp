#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A run can be given all of its trading days (symbol_calendar_days). A C++ host hands the list over whole, and a C
// host names its days one by one (docs/pages/live-surface.md). The run is the same. A chart of days that it joins
// from shorter bars "has the bars that a request shows" (docs/pages/mtf.md), so a day that the list opens ahead of
// the usual hours and closes behind them has all of its bars there.
//
// A handle can run again. Then the list counts that the second run is told: another one, or none, also where a date
// has hours of its own then. Only where nothing new is told does the list of the first run stay. In a run without a
// list "a date that trades behind its hours alone, such as the evening of a holiday, keeps these bars, also if the
// run lists it as a day off" (docs/pages/mtf.md), whatever the run before it was told. The dates and the prices are
// made up.

namespace {
using namespace pineforge;
using Days = std::vector<SessionDates::value_type>;

// Dates of April 2030, whose 1st is a Monday, and times in minutes from midnight UTC. The usual hours are 0930-1600.
constexpr int first = 1, last = 12, tuesday = 2, wednesday = 3, thursday = 4, friday = 5, none = 0;
constexpr bool weekday(int date) { return (date - 1) % 7 < 5; }
constexpr std::int64_t at(int date, int time) {
    return ((native_calendar::native_civil_days(2030, 4, 1) + date - 1) * 1440 + time) * 60'000;
}

struct Hours {
    int opens, closes;
};
constexpr Hours usual{570, 960}, from_eight{480, 1110}, evening{1080, 1170};

// The list up to a week behind the last bar, with one long day and one day that trades in the evening alone.
Days list_of(int long_day, int evening_day = none) {
    Days days;
    for (int date = first; date <= last + 7; ++date) {
        if (!weekday(date)) continue;
        const auto& hours = date == long_day ? from_eight : date == evening_day ? evening : usual;
        days.emplace_back(at(date, hours.opens), at(date, hours.closes));
    }
    return days;
}

// Bars of half an hour, each at the price of its own time: 1530 for the one of 15:30.
std::vector<Bar> bars_of(const Hours& traded, int evening_day = none) {
    std::vector<Bar> bars;
    for (int date = first; date <= last; ++date) {
        if (!weekday(date)) continue;
        const auto& hours = date == evening_day ? evening : traded;
        for (int time = hours.opens; time < hours.closes; time += 30) {
            const double price = time / 60 * 100 + time % 60;
            bars.push_back({price, price, price, price, 1, at(date, time)});
        }
    }
    return bars;
}

// The days with their first and last price and the number of their bars.
std::string text(const std::vector<Bar>& days) {
    std::string all;
    for (const Bar& day : days)
        all += ' ' + std::to_string(std::lround(day.open)) + '-' + std::to_string(std::lround(day.close)) + 'x'
            + std::to_string(std::lround(day.volume));
    return all;
}
std::string expected(int long_day, int evening_day = none) {
    std::string all;
    for (int date = first; date <= last; ++date)
        if (weekday(date))
            all += date == long_day ? " 800-1800x21" : date == evening_day ? " 1800-1900x3" : " 930-1530x13";
    return all;
}

enum How { NothingNew, Whole, OneByOne };
constexpr const char* how_names[]{"nothing new", "handed over whole", "named one by one"};

class Script final : public source::PineStrategyHost {
public:
    explicit Script(const char* chart) : chart_(chart) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600");
    }

    void tell(How how, const Days& days) {
        if (how == Whole) told_ = set_symbol_calendar(days) && told_;
        if (how != OneByOne) return;
        set_syminfo_metadata("symbol_calendar_days", static_cast<double>(days.size()));
        for (std::size_t i = 0; i < days.size(); ++i) {
            const auto day = std::to_string(i);
            set_syminfo_metadata("symbol_calendar_open:" + day, static_cast<double>(days[i].first));
            set_syminfo_metadata("symbol_calendar_close:" + day, static_cast<double>(days[i].second));
        }
    }

    // Whether the run over these bars shows these days.
    bool shows(const std::string& name, const std::vector<Bar>& bars, const std::string& wanted) {
        days_.clear();
        run(bars.data(), static_cast<int>(bars.size()), "30", chart_);
        const auto got = text(days_);
        if (told_ && last_error().empty() && got == wanted) return true;
        std::cerr << "FAIL " << name << ": expected" << wanted << ", got" << got << ", '" << last_error() << "'\n";
        return false;
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (chart_ != "1D") register_security_eval(0, "1D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) days_.push_back(bar);
    }
    void on_source_bar(const Bar& bar) override {
        if (chart_ == "1D") days_.push_back(bar);
    }

    const std::string chart_;
    bool told_ = true;
    std::vector<Bar> days_;  // the chart's, or those of its request for a day
};

// What a second run is told, and which day is a long one then.
struct Second {
    const char* name;
    How how;
    Days days;
    int long_day;
    bool by_its_own_hours = false;
};
}  // namespace

int main() {
    bool ok = true;
    const auto early_and_late = bars_of(from_eight);
    const std::vector<Second> seconds{
        {"nothing new", NothingNew, {}, wednesday},
        {"another list, handed over whole", Whole, list_of(thursday), thursday},
        {"another list, named one by one", OneByOne, list_of(thursday), thursday},
        {"an empty list", Whole, {}, none},
        {"a list of no days", OneByOne, {}, none},
        {"a list of no days, and a date with hours of its own", OneByOne, {}, friday, true},
    };
    for (const How how : {Whole, OneByOne}) {
        const std::string name = std::string("a chart of days, the list ") + how_names[how];
        Script once("1D");
        once.tell(how, list_of(wednesday));
        ok &= once.shows(name, early_and_late, expected(wednesday));
        for (const auto& second : seconds) {
            Script twice("1D");
            twice.tell(how, list_of(wednesday));
            twice.run(early_and_late.data(), static_cast<int>(early_and_late.size()), "30", "1D");
            twice.tell(second.how, second.days);
            if (second.by_its_own_hours) ok &= twice.add_session_correction(20300400 + friday, "0800-1830");
            ok &= twice.shows(name + ", then " + second.name, early_and_late, expected(second.long_day));
        }
    }

    // Tuesday is a day off, told by its date, and trades in its evening alone.
    const auto with_evening = bars_of(usual, tuesday);
    for (const How how : {Whole, OneByOne}) {
        Script twice("30");
        ok &= twice.add_session_holiday(20300400 + tuesday);
        twice.tell(how, list_of(none, tuesday));
        twice.run(with_evening.data(), static_cast<int>(with_evening.size()), "30", "30");
        twice.tell(OneByOne, {});
        ok &= twice.shows(std::string("a requested day, the list ") + how_names[how] + ", then a list of no days",
                          with_evening, expected(none, tuesday));
    }
    return ok ? 0 : 1;
}
