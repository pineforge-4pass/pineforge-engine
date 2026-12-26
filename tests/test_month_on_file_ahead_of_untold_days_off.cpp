#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A month can begin behind days off that nobody has told. With 2000-1900 each day opens on the evening before its date,
// and the first one of the month on the evening of the last day in front of the days off. The exchange's month is on
// file from there on. By the hours that evening is the one of the first day off, which still lies in the month before.
// So the chart's week that begins there counts for the new month, as the file says, and a request shows this month once
// it is over: not on its second week already.
//
// From May on a Monday trades on its weekend, too, from 11:00 on. A bar of a week can show a Friday off by that stamp
// then, and from the first such date on every bar is asked for its period by itself.
//
// A file can also give each month the date of its opening with the time cut off. With 1700-1600 that is the last
// trading day of the month before. If the days are on file, too, that one has a bar of its own, and the run can be told
// hours for it alone. Then the old month goes on up to its end (keeps_its_last_day).
//
// The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* hours = "2000F-1900:3456|2000F3-2359F3,0700-1900:2#20350501/"
                              "1000-1800:3456|1100F2-1500F2,1100F1-1500F1,1000-1800:2";
constexpr Stamp minute = 60'000;
constexpr Stamp january = native_calendar::native_civil_days(2035, 1, 1);  // day 0, a Monday, in UTC
constexpr int first_of_may = 120, last_day = 199;

// Off are the last day of January with the two behind it, a Wednesday to a Friday, and Friday, 1 June.
bool trades(int day) { return day % 7 < 5 && (day < 30 || day > 32) && day != 151; }
int month_of(int day) { return native_calendar::native_civil_date(january + day).month; }

struct Period {
    int first, last;  // its days that trade
    Bar bar;
};
// The weeks or the months of these days, each stamped where its first day opens. `before` is the last day in front.
std::vector<Period> bars_of(bool months) {
    std::vector<Period> bars;
    const auto period_of = [&](int day) { return months ? month_of(day) : day / 7; };
    int before = -3;
    for (int day = 0; day <= last_day; ++day) {
        if (!trades(day)) continue;
        if (bars.empty() || period_of(bars.back().first) != period_of(day)) {
            const bool off = day % 7 == 0 && !trades(day - 3);  // the Friday in front of a Monday
            const Stamp opens = day < first_of_may ? Stamp{before} * 1440 + 1200
                : day % 7 == 0 ? Stamp{day - (off ? 3 : 2)} * 1440 + 660 : Stamp{day} * 1440 + 600;
            const auto price = static_cast<double>((months ? 10'000 : 0) + period_of(day) + 1);
            bars.push_back({day, day, {price, price, price, price, 1, (january * 1440 + opens) * minute}});
        }
        bars.back().last = before = day;
    }
    return bars;
}

struct Script final : source::PineStrategyHost {
    std::vector<double> shown;  // by the request for months on each chart bar

    Script() {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1M", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) known_ = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(known_); }

private:
    double known_ = 0;
};

// Rows of an hour. A month has its number for a price, and a Friday off was told. If `short_day`, February's last day
// ends at noon, and the run is told so.
bool keeps_its_last_day(bool short_day) {
    constexpr int off = 81, last_of_february = 58;
    const std::string name = std::string("months by the date of their opening")
        + (short_day ? ", with hours for the last day alone" : "");
    std::vector<Bar> rows, days, file;
    std::vector<int> months;  // of each row
    const auto add = [](std::vector<Bar>& bars, int day, int hour, double price) {
        bars.push_back({price, price, price, price, 1, ((january + day) * 24 + hour) * 60 * minute});
    };
    for (int day = 0; day <= last_day; ++day) {
        if (day % 7 > 4 || day == off) continue;
        if (months.empty() || months.back() != month_of(day)) add(file, day - 1, 0, month_of(day));
        add(days, day, 0, 100);
        for (int hour = -7; hour < (short_day && day == last_of_february ? 12 : 16); ++hour) {
            add(rows, day, hour, 100);
            months.push_back(month_of(day));
        }
    }
    Script script;
    script.set_syminfo_session("1700-1600:23456");
    const bool taken = script.add_session_holiday(20350323)
        && (!short_day || script.add_session_correction(20350228, "1700-1200"))
        && script.set_native_security_feed("1D", days.data(), static_cast<int>(days.size()))
        && script.set_native_security_feed("1M", file.data(), static_cast<int>(file.size()));
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    if (!taken || !script.last_error().empty() || script.shown.size() != rows.size()) {
        std::cerr << "FAIL [" << name << "]: " << script.shown.size() << " chart bars of " << rows.size() << ", '"
                  << script.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i + 1 < rows.size(); ++i) {
        const int over = months[i] - (months[i] == months[i + 1]);
        if (over < 1 || script.shown[i] == over) continue;
        std::cerr << "FAIL [" << name << "] on chart bar " << i + 1 << ": expected the month " << over << ", got "
                  << script.shown[i] << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    if (!keeps_its_last_day(false) || !keeps_its_last_day(true)) return 1;
    const auto weeks = bars_of(false), months = bars_of(true);
    std::vector<Bar> rows, file;
    for (const Period& week : weeks) rows.push_back(week.bar);
    for (const Period& month : months) file.push_back(month.bar);
    Script script;
    const bool taken = script.set_native_security_feed("1M", file.data(), static_cast<int>(file.size()));
    script.run(rows.data(), static_cast<int>(rows.size()), "1W", "1W");
    if (!taken || !script.last_error().empty() || script.shown.size() != rows.size()) {
        std::cerr << "FAIL: " << script.shown.size() << " chart bars of " << rows.size() << ", '"
                  << script.last_error() << "'\n";
        return 1;
    }
    // What is over with the last row depends on the ones that aren't there.
    for (std::size_t i = 0; i + 1 < weeks.size(); ++i) {
        const int its = month_of(weeks[i].last), over = its - (its == month_of(weeks[i + 1].first));
        const double want = over ? 10'001 + over : 0;
        if (script.shown[i] == want) continue;
        std::cerr << "FAIL: on the week that ends with day " << weeks[i].last << " the request shows "
                  << script.shown[i] << ", expected " << want << '\n';
        return 1;
    }
    return 0;
}
