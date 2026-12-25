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

// A chart of weeks or months with the days beside it. A day can be stamped at midnight, by UTC or by the exchange's
// clock, and a share opens behind that. Each chart bar has its own days all the same: the first one has its first day,
// and the last one ends with its own last day, also if the file of days goes on. So no request shows a price from
// behind the chart bar. The chart's bars can have other stamps than the days. A Saturday that trades counts for the
// week in which it lies. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute, day = 24 * hour;
constexpr Stamp on(int year, int month, int date) { return native_calendar::native_civil_days(year, month, date); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
int month_of(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return civil.year * 12 + civil.month - 1;
}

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

// The days begin with a quarter and go on behind the chart, which ends with the week of 6 February or with February.
constexpr Stamp first_date = on(2023, 1, 2), day_off = on(2023, 1, 16), last_date = on(2023, 3, 10);
constexpr Stamp trading_saturdays[]{on(2023, 1, 28), on(2023, 2, 11)};
struct Chart {
    const char *timeframe, *longer;
    Stamp behind;  // the first date behind the chart

    bool weeks() const { return timeframe[1] == 'W'; }
    bool one_bar(Stamp a, Stamp b) const { return weeks() ? (a + 3) / 7 == (b + 3) / 7 : month_of(a) == month_of(b); }
    // Whether both dates lie in one bar of the longer timeframe: a month beside weeks, a quarter beside months.
    bool one_longer(Stamp a, Stamp b) const {
        return weeks() ? month_of(a) == month_of(b) : month_of(a) / 3 == month_of(b) / 3;
    }
};
constexpr Chart charts[]{{"1W", "1M", on(2023, 2, 13)}, {"1M", "3M", on(2023, 3, 1)}};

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
    const std::string longer;
    std::vector<std::vector<double>> days;  // of each chart bar
    std::vector<double> whole, newest;      // the longer bar with lookahead, and a day without it

    explicit Reader(const char* timeframe) : longer(timeframe) {}

    void configure_security_evaluators() override {
        const std::string date = "1D";
        security_eval_states_.clear();
        register_security_lower_tf_eval(0, date, input_tf_);
        register_security_eval(1, longer, input_tf_, true, false);
        register_security_eval(2, date, input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        if (id == 0) held_.push_back(bar.close);
        if (id == 1) whole_ = bar.close;
        if (id == 2) day_ = bar.close;
    }
    void on_source_bar(const Bar&) override {
        days.push_back(std::move(held_));
        held_.clear();
        whole.push_back(whole_);
        newest.push_back(day_);
    }

private:
    std::vector<double> held_;
    double whole_ = 0, day_ = 0;
};

std::string text(const std::vector<double>& prices) {
    std::string all;
    for (const double one : prices) {
        const auto date = native_calendar::native_civil_date(first_date + static_cast<Stamp>(one) - 1);
        all += (all.empty() ? "" : " ") + std::to_string(date.day) + '.' + std::to_string(date.month) + '.';
    }
    return all.empty() ? "nothing" : all;
}

bool check(const Market& market, const Chart& chart, At bars_at, At days_at) {
    std::vector<Bar> bars, days;
    std::vector<std::vector<double>> own;  // the days of each chart bar
    std::vector<Stamp> begins, traded;     // its first date, and all dates of the chart
    for (Stamp date = first_date; date <= last_date; ++date) {
        if (!trades(market, date)) continue;
        const double paid = price(date);
        days.push_back({paid, paid, paid, paid, 1, stamp(market, date, days_at)});
        if (date >= chart.behind) continue;
        if (begins.empty() || !chart.one_bar(begins.back(), date)) {
            bars.push_back({paid, paid, paid, paid, 1, stamp(market, date, bars_at)});
            begins.push_back(date);
            own.emplace_back();
        }
        bars.back().high = bars.back().close = paid;
        own.back().push_back(paid);
        traded.push_back(date);
    }
    const std::string name = std::string("[") + market.hours + ' ' + market.zone + ", chart of " + chart.timeframe
        + " stamped at " + names[static_cast<int>(bars_at)] + ", days at " + names[static_cast<int>(days_at)] + "] ";
    Reader reader(chart.longer);
    reader.set_syminfo_type(market.type);
    reader.set_syminfo_timezone(market.zone);
    reader.set_syminfo_session(market.hours);
    const bool ready = strategy_add_syminfo_session_holiday(static_cast<BacktestEngine*>(&reader), 20230116) == 0
        && reader.set_aux_security_feed(days.data(), static_cast<int>(days.size()), "1D");
    if (ready) reader.run(bars.data(), static_cast<int>(bars.size()), chart.timeframe, chart.timeframe);
    if (!ready || !reader.last_error().empty() || reader.days.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << "expected " << bars.size() << " bars without an error, got "
                  << reader.days.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t bar = 0; bar < bars.size(); ++bar) {
        // The longer bar in which this one opens, as far as the chart goes.
        Stamp last = begins[bar];
        for (const Stamp date : traded)
            if (date > last && chart.one_longer(begins[bar], date)) last = date;
        const std::vector<double> want{price(last), own[bar].back()}, got{reader.whole[bar], reader.newest[bar]};
        if (reader.days[bar] == own[bar] && got == want) continue;
        ok = false;
        std::cerr << "FAIL " << name << "the bar of " << text({price(begins[bar])}) << ": expected the days "
                  << text(own[bar]) << ", the " << chart.longer << " and the newest day up to " << text(want)
                  << "; got " << text(reader.days[bar]) << " and " << text(got) << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const auto& market : markets)
        for (const auto& chart : charts)
            for (const At bars_at : {At::opening, At::utc_midnight, At::own_midnight})
                for (const At days_at : {At::opening, At::utc_midnight, At::own_midnight})
                    ok = check(market, chart, bars_at, days_at) && ok;
    return ok ? 0 : 1;
}
