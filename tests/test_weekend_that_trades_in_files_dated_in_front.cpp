#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// The exchange's files can give each day, week and month the date in front of its first trading day, as the midnights
// of a place east of Greenwich have in UTC. The prices of the chart's rows tell the run so. A Saturday or a Sunday can
// trade by day, and nobody has told the run. By the hours a Monday opens behind the date in front of it. But the bar on
// file with that date is the one of the Saturday or the Sunday, and a month can begin with it.
//
// "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md).
// Here these are the days, the weeks and the months on file, on a chart of an hour and on one of days. The k-th row
// trades at k, so a close says with which row its period ends. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2035, month, day); }
constexpr Stamp from = on(3, 5), until = on(11, 9);  // a Monday and a Friday
constexpr std::array units{"1D", "1W", "1M"};

struct Market {
    const char* hours;
    std::array<std::array<int, 2>, 2> parts;  // in minutes from the midnight of the date, the night first
};
constexpr Market markets[]{{"1800-1700:23456", {{{-360, 0}, {0, 1020}}}},
                           {"1700-0100,0900-1500:23456", {{{-420, 60}, {540, 900}}}}};
struct Weekend {
    const char* name;
    Stamp trades;  // by day alone
};
constexpr Weekend weekends[]{{"a Saturday begins September", on(9, 1)}, {"a Sunday begins July", on(7, 1)}};

struct Script final : source::PineStrategyHost {
    struct Look {
        int row;  // the last one of the chart bar
        std::array<int, units.size()> shown;
    };
    std::vector<Look> looks;

    explicit Script(const char* hours) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }

private:
    std::array<int, units.size()> now_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t unit = 0; unit < units.size(); ++unit)
            register_security_eval(static_cast<int>(unit), units[unit], input_tf_, false, false);
    }
    void evaluate_security(int unit, const Bar& bar, bool complete) override {
        if (complete) now_[static_cast<std::size_t>(unit)] = static_cast<int>(bar.close);
    }
    void on_source_bar(const Bar& bar) override { looks.push_back({static_cast<int>(bar.close), now_}); }
};

std::array<Stamp, units.size()> periods_of(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return {date, (date + 3) / 7, civil.year * 12 + civil.month};
}

bool check(const Market& market, const Weekend& weekend, const char* chart) {
    std::vector<Bar> rows;
    std::vector<Stamp> dates{0};  // of the rows, from the first one on
    std::array<std::vector<Bar>, units.size()> files;
    for (Stamp date = from; date <= until; ++date) {
        if ((date + 3) % 7 > 4 && date != weekend.trades) continue;
        const double first = static_cast<double>(rows.size() + 1);
        for (const auto& part : market.parts)
            for (int at = part[0]; at < part[1]; at += 60) {
                if (date == weekend.trades && part[0] < 0) continue;
                const auto price = static_cast<double>(rows.size() + 1);
                rows.push_back({price, price, price, price, 1, (date * 1440 + at) * minute});
                dates.push_back(date);
            }
        for (std::size_t unit = 0; unit < units.size(); ++unit) {
            const auto before = files[unit].empty() ? -1 : periods_of(dates[static_cast<std::size_t>(first) - 1])[unit];
            if (periods_of(date)[unit] != before)
                files[unit].push_back({first, first, first, first, 1, (date - 1) * 1440 * minute});
            files[unit].back().high = files[unit].back().close = static_cast<double>(rows.size());
        }
    }
    Script script(market.hours);
    bool ok = true;
    for (std::size_t unit = 0; unit < units.size(); ++unit)
        ok = ok && script.set_native_security_feed(units[unit], files[unit].data(),
                                                   static_cast<int>(files[unit].size()));
    if (ok) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
    const std::string name = std::string("[") + market.hours + ", " + weekend.name + ", a chart of " + chart + "] ";
    if (!ok || !script.last_error().empty() || script.looks.size() < 180) {
        std::cerr << "NOT COMPARED " << name << script.looks.size() << " chart bars, '" << script.last_error() << "'\n";
        return false;
    }
    for (std::size_t unit = 0; unit < units.size(); ++unit) {
        const auto period_at = [&](int row) { return periods_of(dates[static_cast<std::size_t>(row)])[unit]; };
        int over = 0, row = 0;  // the last row of the period that has ended last
        // The first month has begun ahead of the data, and behind the last chart bar nothing says whether its week goes
        // on. Neither is asked.
        for (std::size_t bar = 0; bar + 1 < script.looks.size(); ++bar) {
            const auto& look = script.looks[bar];
            for (; row < look.row; ++row)
                if (row && period_at(row) != period_at(row + 1)) over = row;
            if (period_at(row) != period_at(row + 1)) over = row;
            if (!over || period_at(over) == period_at(1) || look.shown[unit] == over) continue;
            const auto civil = native_calendar::native_civil_date(dates[static_cast<std::size_t>(look.row)]);
            std::cerr << "FAIL " << name << units[unit] << " on a bar of " << civil.month << '/' << civil.day
                      << ": expected the one that ends with row " << over << ", got row " << look.shown[unit] << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Weekend& weekend : weekends)
            for (const char* const chart : {"60", "1D"}) ok &= check(market, weekend, chart);
    return ok ? 0 : 1;
}
