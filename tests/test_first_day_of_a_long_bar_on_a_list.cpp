#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A chart can be run from a file's own weekly or monthly bars beside a feed of hours. "With lookahead on, it sees the
// period that holds the chart bar's start" (docs/pages/mtf.md), so a requested day is the first one of that bar, and
// with lookahead off it is the last one. That is so wherever the file stamps the bar: at the opening of its first day,
// or at midnight of this day's date, by the exchange's clock or by UTC. Hours with a night in front of the day, as
// 1900-0745,0830-1320, put the night of a Monday on Friday's evening. A list of all trading days can have it on
// Sunday's, and midnight in UTC can lie an hour ahead of that opening. The bar begins with Monday's trading all the
// same. The dates and the prices are made up: the hours count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp first = native_calendar::native_civil_days(2029, 1, 1);  // a Monday
constexpr Stamp last = native_calendar::native_civil_days(2029, 6, 29);  // a Friday, the last date of its month
constexpr Stamp off = first + 35;                                        // a Monday that isn't on the list

// The clocks of these zones never change. At midnight in UTC it is 18:00 in the first one and 19:00 in the second.
struct Zone {
    const char* name;
    int behind_utc;  // in minutes
};
constexpr Zone zones[]{{"America/Costa_Rica", 360}, {"America/Bogota", 300}};

enum Stamped { AtTheOpening, AtMidnight, AtMidnightUtc };
constexpr const char* stamp_names[]{"stamped at the opening", "stamped at midnight", "stamped at midnight UTC"};

struct Shown {
    int from = 0, to = 0;  // the numbers of the first and the last hour
    bool operator==(const Shown& other) const { return from == other.from && to == other.to; }
};

struct Data {
    std::vector<Bar> chart, hours;
    std::vector<SessionDates::value_type> list;
    std::vector<Shown> first_days, last_days;  // of each chart bar
};
Data data_of(const Zone& zone, Stamped stamped, bool months) {
    const auto at = [&](Stamp date, int minutes) { return (date * 1440 + zone.behind_utc + minutes) * 60'000; };
    const auto bar_of = [&](Stamp date) {
        return months ? static_cast<Stamp>(native_calendar::native_civil_date(date).month) : (date - first) / 7;
    };
    Data data;
    Stamp held = -1;  // the week or the month of the newest chart bar
    for (Stamp date = first; date <= last; ++date) {
        if ((date - first) % 7 > 4 || date == off) continue;
        const int from = static_cast<int>(data.hours.size()) + 1;
        const auto trade = [&](int minutes) {
            const auto price = static_cast<double>(data.hours.size() + 1);
            data.hours.push_back({price, price, price, price, 1, at(date, minutes)});
        };
        for (int minutes = -300; minutes < 465; minutes += 60) trade(minutes);  // from 19:00 to 7:45
        for (int minutes = 510; minutes < 800; minutes += 60) trade(minutes);   // from 8:30 to 13:20
        const Shown day{from, static_cast<int>(data.hours.size())};
        data.list.emplace_back(at(date, -300), at(date, 800));
        if (bar_of(date) != held) {
            held = bar_of(date);
            const double open = from;
            const auto stamp = stamped == AtMidnightUtc ? date * 86'400'000
                                                        : at(date, stamped == AtMidnight ? 0 : -300);
            data.chart.push_back({open, open, open, open, 1, stamp});
            data.first_days.push_back(day);
            data.last_days.push_back(day);
        }
        data.chart.back().high = data.chart.back().close = day.to;
        data.last_days.back() = day;
    }
    return data;
}

struct Script final : source::PineStrategyHost {
    std::vector<std::pair<Shown, Shown>> looks;  // on each chart bar, with lookahead and without it

    explicit Script(const Zone& zone) {
        set_syminfo_timezone(zone.name);
        set_syminfo_session("1900-0745,0830-1320:23456");
        set_syminfo_type("futures");
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, true, false);
        register_security_eval(1, "D", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const Shown shown{static_cast<int>(bar.open), static_cast<int>(bar.close)};
        if (id == 0) now_.first = shown;
        else if (complete) now_.second = shown;
    }
    void on_source_bar(const Bar&) override { looks.push_back(now_); }

    std::pair<Shown, Shown> now_;
};

bool check(const Zone& zone, Stamped stamped, bool months) {
    const auto data = data_of(zone, stamped, months);
    const std::string chart = months ? "1M" : "1W";
    const auto name = "chart " + chart + ", " + stamp_names[stamped] + ", " + zone.name;
    Script script(zone);
    const bool taken = script.set_symbol_calendar(data.list)
        && script.set_aux_security_feed(data.hours.data(), static_cast<int>(data.hours.size()), "60");
    if (taken) script.run(data.chart.data(), static_cast<int>(data.chart.size()), chart, chart);
    if (!taken || !script.last_error().empty() || script.looks.size() != data.chart.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << data.chart.size() << " chart bars, got "
                  << script.looks.size() << ", '" << script.last_error() << "'\n";
        return false;
    }
    // The hours of a file's first night can lie ahead of its first bar.
    for (std::size_t bar = 1; bar < script.looks.size(); ++bar) {
        const auto& [ahead, over] = script.looks[bar];
        const auto &first_day = data.first_days[bar], &last_day = data.last_days[bar];
        if (ahead == first_day && over == last_day) continue;
        const auto words = [](const Shown& day) { return std::to_string(day.from) + " to " + std::to_string(day.to); };
        std::cerr << "FAIL [" << name << "] bar " << bar + 1 << ": expected the hours " << words(first_day)
                  << " with lookahead and " << words(last_day) << " without it, got " << words(ahead) << " and "
                  << words(over) << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Zone& zone : zones)
        for (const Stamped stamped : {AtTheOpening, AtMidnight, AtMidnightUtc})
            for (const bool months : {false, true}) ok &= check(zone, stamped, months);
    return ok ? 0 : 1;
}
