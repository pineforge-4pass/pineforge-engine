#include <pineforge/source/pine_strategy_host.hpp>

#include "../src/timezone.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <vector>

// By hours in several entries a run looks for the day of each of the exchange's daily bars, for one of them can be that
// of a date which the entries leave out, such as a Saturday. The dates around it ask for a date again: what is said of
// it, which bar holds it and what the hours make of it. That is worked out once and not for each of them, so a day on
// file takes no more than so many looks at the hours. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440;
constexpr Stamp monday = 1'898'812'800'000 / minute;  // 4 March 2030, 00:00 UTC, in minutes

struct Host final : source::PineStrategyHost {
    double last = 0;

    explicit Host(const char* hours) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override { if (complete) last = bar.close; }
    void on_source_bar(const Bar&) override {}
};

struct Market {
    const char* hours;
    bool night;  // from 17:00 to 01:00 in front of the day, on Friday's evening for a Monday
};
constexpr Market markets[]{{"1700F-0100,0900-1500:3456|1700F3-0100F2,0900-1500:2", true},
                           {"0900-1400#20300301/0900-1500", false}};

// The looks at the hours of a run over so many trading days on a chart of an hour, with a bar of each day on file. The
// price of a row is its number, and that of a day on file lies a quarter above its last row. None: the run failed.
std::uint64_t looks_of(const Market& market, int days) {
    std::vector<Bar> rows, file;
    for (int day = 0, date = 0; day < days; ++day, ++date) {
        while (date % 7 > 4) ++date;
        const auto first = static_cast<double>(rows.size() + 1);
        const auto add = [&](Stamp from, Stamp until) {
            for (Stamp at = from; at < until; at += 60) {
                const auto price = static_cast<double>(rows.size() + 1);
                rows.push_back({price, price, price, price, 1, (monday + date * whole_day + at) * minute});
            }
        };
        if (market.night) add(date % 7 ? -420 : -3300, date % 7 ? 60 : -2820);
        add(540, 900);
        const auto close = static_cast<double>(rows.size()) + 0.25;
        file.push_back({first, close, first, close, 1, (monday + date * whole_day) * minute});
    }
    Host host(market.hours);
    const bool taken = host.set_native_security_feed("D", file.data(), static_cast<int>(file.size()));
    const auto before = tz_util::ZoneRestoreScope::calendar_lookups_for_test;
    if (taken) host.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    const auto looks = tz_util::ZoneRestoreScope::calendar_lookups_for_test - before;
    if (taken && host.last_error().empty() && host.last == file.back().close) return looks;
    std::cerr << "NOT PLAYED [" << market.hours << "] over " << days << " days: the last day shows " << host.last
              << " and not " << file.back().close << ", '" << host.last_error() << "'\n";
    return 0;
}

// How many looks each of the later days takes.
bool check(const Market& market) {
    constexpr int fewer = 40, more = 100;
    constexpr double most = 560;
    const auto some = looks_of(market, fewer), all = looks_of(market, more);
    if (!some || !all) return false;
    const double each = static_cast<double>(all - some) / (more - fewer);
    if (each <= most) return true;
    std::cerr << "FAIL [" << market.hours << "] each day on file takes " << each << " looks at the hours, " << most
              << " at most\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets) ok &= check(market);
    return ok ? 0 : 1;
}
