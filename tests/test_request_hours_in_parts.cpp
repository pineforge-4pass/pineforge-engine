// Hours in several parts change from a date on or on some weekdays, and with them the time
// at which a day begins. A requested day, week or month holds all bars of its trading dates
// all the same, and a day is named by its first bar. Every bar has volume 1, so the volume
// of a requested bar counts the bars in it. The dates are real, the prices made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp hour = 3'600'000, day = 24 * hour, step = hour / 12;

// Days since 1970-01-01, a Thursday.
constexpr Stamp on(int month, int date) { return native_calendar::native_civil_days(2024, month, date); }
constexpr Stamp weekday(Stamp date) { return (date + 3) % 7; }  // 0 = Monday

// A trading date begins on the evening before.
struct Hours {
    int opens, closes;
};

struct Row {
    const char* session;
    Hours (*hours)(Stamp date);
    int week, month;  // Bars of the week from 8 January on and of February.
};

struct Period {
    Stamp name;
    double open, close, bars;
    std::size_t shown;  // The chart bar that reads it first.
};

class Reader final : public source::PineStrategyHost {
public:
    explicit Reader(const char* request) : request_(request) {}
    std::vector<Period> periods;
    std::size_t bars = 0;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, request_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) periods.push_back({bar.timestamp, bar.open, bar.close, bar.volume, bars});
    }
    void on_source_bar(const Bar&) override { ++bars; }
    const char* request_;
};

// The rule: the bars of one trading date belong together, and so do those of its week and
// of its month. Bars of five minutes from Thursday 4 January to Friday 1 March.
std::vector<Period> chart_of(const Row& row, char unit, std::vector<Bar>& bars) {
    std::vector<Period> periods;
    Stamp before = 0;
    for (Stamp date = on(1, 4); date <= on(3, 1); ++date) {
        if (weekday(date) > 4) continue;
        const auto [opens, closes] = row.hours(date);
        const Stamp first = (date - 1) * day + opens * hour, end = date * day + closes * hour;
        const Stamp period = unit == 'D' ? date : unit == 'W' ? date - weekday(date)
            : static_cast<Stamp>(native_calendar::native_civil_date(date).month);
        if (period != before) periods.push_back({first, 100 + static_cast<double>(bars.size()), 0, 0, 0});
        before = period;
        for (Stamp at = first; at < end; at += step) {
            const double price = 100 + static_cast<double>(bars.size());
            bars.push_back({price, price, price, price, 1, at});
        }
        auto& now = periods.back();
        now.close = bars.back().close;
        now.bars = now.close - now.open + 1;
        now.shown = bars.size() - 1;
    }
    return periods;
}

bool check(const Row& row, const char* request, bool daily_bars) {
    const char unit = *request;
    std::vector<Bar> bars;
    auto periods = chart_of(row, unit, bars);
    // The week and the month that the chart begins in are left out. The last period isn't compared.
    if (unit != 'D') periods.erase(periods.begin());
    periods.pop_back();
    const auto name = std::string(row.session) + ", \"" + request + (daily_bars ? "\" with daily bars" : "\"");
    if (const int given = unit == 'W' ? row.week : row.month; unit != 'D' && periods.front().bars != given) {
        std::cerr << "FAIL " << name << ": the table says " << given << " bars, the rule "
                  << periods.front().bars << '\n';
        return false;
    }

    Reader reader(request);
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session(row.session);
    reader.set_syminfo_type("cfd");
    bool ready = true;
    if (daily_bars) {
        std::vector<Bar> unused, daily;
        for (const auto& date : chart_of(row, 'D', unused))
            daily.push_back({date.open, date.close, date.open, date.close, date.bars, date.name});
        ready = reader.set_native_security_feed("D", daily.data(), static_cast<int>(daily.size()));
    }
    if (ready) reader.run(bars.data(), static_cast<int>(bars.size()), "5", "5");
    if (!ready || reader.last_run_status() || !reader.last_error().empty() || reader.bars != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected setup 1, status 0, no error and " << bars.size()
                  << " bars; got " << ready << ", " << reader.last_run_status() << ", '" << reader.last_error()
                  << "' and " << reader.bars << '\n';
        return false;
    }
    for (std::size_t i = 0; i < periods.size(); ++i) {
        const auto& want = periods[i];
        const auto got = i < reader.periods.size() ? reader.periods[i] : Period{};
        const bool named = unit != 'D' || got.name == want.name;
        if (named && got.open == want.open && got.close == want.close && got.bars == want.bars
            && got.shown == want.shown) continue;
        std::cerr << "FAIL " << name << ": period " << i + 1 << ", expected name/open/close/bars/shown on "
                  << want.name << '/' << want.open << '/' << want.close << '/' << want.bars << '/' << want.shown
                  << ", got " << got.name << '/' << got.open << '/' << got.close << '/' << got.bars << '/'
                  << got.shown << '\n';
        return false;
    }
    if (reader.periods.size() <= periods.size() + 1) return true;
    std::cerr << "FAIL " << name << ": expected at most " << periods.size() + 1 << " periods, got "
              << reader.periods.size() << '\n';
    return false;
}
}  // namespace

int main() {
    const Row parts[] = {
        {"1700-1600#20240108/1800-1700",
         [](Stamp date) { return date < on(1, 8) ? Hours{17, 16} : Hours{18, 17}; }, 1380, 5796},
        {"1800-1700:2345|1800-1600:6",
         [](Stamp date) { return weekday(date) == 4 ? Hours{18, 16} : Hours{18, 17}; }, 1368, 5748},
    };
    // The same hours alone and other nights in parts.
    const Row others[] = {
        {"1800-1700", [](Stamp) { return Hours{18, 17}; }, 1380, 5796},
        {"1800-1700:23456", [](Stamp) { return Hours{18, 17}; }, 1380, 5796},
        {"1700-1600#20240108/1700-1200#20240109/1700-1600",
         [](Stamp date) { return date == on(1, 8) ? Hours{17, 12} : Hours{17, 16}; }, 1332, 5796},
        {"1700-1600:2345|1700-1500:6",
         [](Stamp date) { return weekday(date) == 4 ? Hours{17, 15} : Hours{17, 16}; }, 1368, 5748},
    };
    bool ok = true;
    for (const char* request : {"D", "W", "M"}) {
        for (const auto& row : parts)
            for (const bool daily_bars : {false, true}) ok &= check(row, request, daily_bars);
        for (const auto& row : others) ok &= check(row, request, false);
    }
    return ok ? 0 : 1;
}
