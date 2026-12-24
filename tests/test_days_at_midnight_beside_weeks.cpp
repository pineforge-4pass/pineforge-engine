#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// A chart of weeks with the days beside it. A day can be stamped at midnight, by UTC or by the exchange's clock, and a
// share opens behind that. Each week has its own days all the same: the first one has its Monday, and the last one ends
// with its own last day, also if the file of days goes on. So no request shows a price of the week behind the chart.
// The weeks can have other stamps than the days. A Saturday that trades counts for the week in which it lies. The dates
// and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute, day = 24 * hour;
constexpr Stamp on(int month, int date) { return native_calendar::native_civil_days(2023, month, date); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0

struct Market {
    const char *hours, *zone, *type;
    Stamp behind;  // UTC less the exchange's clock on every date here
    Stamp opens;   // from the midnight of the date, by that clock
    bool saturdays;
};
constexpr Market markets[]{{"0930-1600", "America/New_York", "stock", 5 * hour, 9 * hour + 30 * minute, true},
                           {"0900-1500", "Asia/Tokyo", "stock", -9 * hour, 9 * hour, true},
                           {"1700-1600", "America/Chicago", "futures", 6 * hour, -7 * hour, false}};

enum class At { opening, utc_midnight, own_midnight };
constexpr const char* names[]{"the opening", "midnight by UTC", "the exchange's midnight"};

// The chart ends with the week of 6 February, and the days go on to the end of the month.
constexpr Stamp first_date = on(1, 2), day_off = on(1, 16), behind_chart = on(2, 13), last_date = on(2, 28);
constexpr Stamp trading_saturdays[]{on(1, 28), on(2, 11)};

bool trades(const Market& market, Stamp date) {
    const auto* const end = std::end(trading_saturdays);
    return weekday(date) < 5 ? date != day_off
        : market.saturdays && std::find(std::begin(trading_saturdays), end, date) != end;
}
Stamp stamp(const Market& market, Stamp date, At at) {
    return date * day + (at == At::utc_midnight ? 0 : market.behind + (at == At::opening ? market.opens : 0));
}
double price(Stamp date) { return static_cast<double>(date - first_date + 1); }

struct Reader final : source::PineStrategyHost {
    std::vector<std::vector<double>> days;  // of each chart bar
    std::vector<double> months, newest;     // January or February with lookahead, and a day without it

    void configure_security_evaluators() override {
        const std::string date = "1D", month = "1M";
        security_eval_states_.clear();
        register_security_lower_tf_eval(0, date, input_tf_);
        register_security_eval(1, month, input_tf_, true, false);
        register_security_eval(2, date, input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        if (id == 0) held_.push_back(bar.close);
        if (id == 1) month_ = bar.close;
        if (id == 2) day_ = bar.close;
    }
    void on_source_bar(const Bar&) override {
        days.push_back(std::move(held_));
        held_.clear();
        months.push_back(month_);
        newest.push_back(day_);
    }

private:
    std::vector<double> held_;
    double month_ = 0, day_ = 0;
};

std::string text(const std::vector<double>& prices) {
    std::string all;
    for (const double one : prices) {
        const auto date = native_calendar::native_civil_date(first_date + static_cast<Stamp>(one) - 1);
        all += (all.empty() ? "" : " ") + std::to_string(date.day) + '.' + std::to_string(date.month) + '.';
    }
    return all.empty() ? "nothing" : all;
}

bool check(const Market& market, At weeks_at, At days_at) {
    std::vector<Bar> weeks, days;
    std::vector<std::vector<double>> own;  // the days of each week
    std::vector<Stamp> begins;             // its first date
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (!trades(market, date)) continue;
        const double paid = price(date);
        days.push_back({paid, paid, paid, paid, 1, stamp(market, date, days_at)});
        if (date >= behind_chart) continue;
        if (begins.empty() || date - weekday(date) != begins.back() - weekday(begins.back())) {
            weeks.push_back({paid, paid, paid, paid, 1, stamp(market, date, weeks_at)});
            begins.push_back(date);
            own.emplace_back();
        }
        weeks.back().high = weeks.back().close = paid;
        own.back().push_back(paid);
    }
    const std::string name = std::string("[") + market.hours + ' ' + market.zone + ", weeks stamped at "
        + names[static_cast<int>(weeks_at)] + ", days at " + names[static_cast<int>(days_at)] + "] ";
    Reader reader;
    reader.set_syminfo_type(market.type);
    reader.set_syminfo_timezone(market.zone);
    reader.set_syminfo_session(market.hours);
    const bool ready = strategy_add_syminfo_session_holiday(static_cast<BacktestEngine*>(&reader), 20230116) == 0
        && reader.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D");
    if (ready) reader.run(weeks.data(), static_cast<int>(weeks.size()), "1W", "1W");
    if (!ready || !reader.last_error().empty() || reader.days.size() != weeks.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << weeks.size() << " weeks without an error, got "
                  << reader.days.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    // Days ahead of the first week's stamp are no part of the chart.
    for (std::size_t week = weeks_at != days_at; week < weeks.size(); ++week) {
        const auto date = native_calendar::native_civil_date(begins[week]);
        // The month in which the week opens, as far as the chart goes.
        const double month = date.month == 1 ? price(on(1, 31)) : own.back().back();
        const std::vector<double> want{month, own[week].back()}, got{reader.months[week], reader.newest[week]};
        if (reader.days[week] == own[week] && got == want) continue;
        ok = false;
        std::cerr << "FAIL " << name << "the week of " << date.day << '.' << date.month << ".: expected the days "
                  << text(own[week]) << ", the month and the newest day up to " << text(want) << "; got "
                  << text(reader.days[week]) << " and " << text(got) << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const At weeks_at : {At::opening, At::utc_midnight, At::own_midnight})
            for (const At days_at : {At::opening, At::utc_midnight, At::own_midnight})
                ok = check(market, weeks_at, days_at) && ok;
    return ok ? 0 : 1;
}
