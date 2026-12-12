// A month on fifteen-minute bars of an invented night and day session.
#include <pineforge/series.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <map>
#include <utility>
#include <vector>

namespace {

using pineforge::Bar;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000, day = 1440 * minute;
// Day zero is Monday, February 1, 2027. February ends on a weekend.
constexpr Stamp at(int date, int hour, int mins = 0) {
    return (20'850 + date) * day + (hour * 60 + mins) * minute;
}

double price(int date, int slot) { return 2000 + 10 * date + slot; }

struct Request {
    double previous_close;
    Stamp previous_time, time;
    double opening_price;
};

struct Reading {
    Stamp trading_day, open, close;
    Request request;
};

class Month final : public pineforge::source::PineStrategyHost {
public:
    Month() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("2000-0600,1100-1300:23456");
        register_security_eval(0, "M", "15", false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (!complete) return;
        closes.push(bar.close);
        times.push(bar.timestamp);
        opening_price = bar.open;
    }
    void on_source_bar(const Bar& bar) override {
        const auto t = bar.timestamp;
        reads[t] = {pine_time_tradingday_calendar(t),
                    pineforge::pine_time(t, "M", "", "", script_tf_,
                                         syminfo_.timezone, syminfo_.session),
                    pineforge::pine_time_close(t, "M", "", "", script_tf_,
                                               syminfo_.timezone, syminfo_.session),
                    {closes[1], times[1], times[0], opening_price}};
    }
    std::map<Stamp, Reading> reads;

private:
    pineforge::Series<double> closes{2};
    pineforge::Series<Stamp> times{2};
    double opening_price = 0;
};

struct Chart {
    std::vector<Bar> bars;
    std::vector<std::pair<Stamp, Stamp>> days;
    int through_first_night = 0;
};

Chart make_chart(bool friday_closed) {
    Chart chart;
    int prior = -63;  // November 30. The first complete month is December.
    for (int date = -62; date <= 59; ++date) {
        if ((date + 63) % 7 >= 5 || (friday_closed && date == 25)) continue;
        chart.days.emplace_back(at(prior, 20), at(date, 13));
        const Stamp slots[] = {at(prior, 20), at(prior + 1, 4), at(date, 11),
                               at(date, 12, 30), at(date, 12, 45)};
        for (int i = 0; i < 5; ++i) {
            const double p = price(date, i);
            chart.bars.push_back({p, p, p, p, 1, slots[i]});
            if (date == 0 && i == 0)
                chart.through_first_night = static_cast<int>(chart.bars.size());
        }
        prior = date;
    }
    return chart;
}

int failures = 0;

bool run(Month& host, const Chart& chart, int count, bool calendar, const char* row) {
    if (calendar && !host.set_symbol_calendar(chart.days)) {
        std::fprintf(stderr, "%s NOT COMPARED: expected calendar accepted, got refused\n", row);
        return false;
    }
    host.run(chart.bars.data(), count, "15", "15");
    if (!host.last_error().empty() || static_cast<int>(host.reads.size()) != count) {
        std::fprintf(stderr, "%s NOT COMPARED: expected %d bars and no error, got %zu and '%s'\n",
                     row, count, host.reads.size(), host.last_error().c_str());
        return false;
    }
    for (int i = 0; i < count; ++i) {
        if (host.reads.count(chart.bars[i].timestamp) == 0) {
            std::fprintf(stderr, "%s NOT COMPARED: expected bar %lld, got no reading\n", row,
                         static_cast<long long>(chart.bars[i].timestamp));
            return false;
        }
    }
    return true;
}

void clock_at(const Month& host, const char* row, Stamp bar, int trading_day,
              Stamp open, Stamp close) {
    const auto& got = host.reads.at(bar);
    if (got.trading_day == at(trading_day, 0) && got.open == open && got.close == close) return;
    ++failures;
    std::fprintf(stderr, "%s FAIL at %lld: expected day/open/close %lld/%lld/%lld,"
                 " got %lld/%lld/%lld\n", row, static_cast<long long>(bar),
                 static_cast<long long>(at(trading_day, 0)), static_cast<long long>(open),
                 static_cast<long long>(close), static_cast<long long>(got.trading_day),
                 static_cast<long long>(got.open), static_cast<long long>(got.close));
}

void request_at(const Month& host, const char* row, Stamp bar, const Request& want) {
    const auto& got = host.reads.at(bar).request;
    if (got.previous_close == want.previous_close && got.previous_time == want.previous_time
        && got.time == want.time && got.opening_price == want.opening_price) return;
    ++failures;
    std::fprintf(stderr, "%s FAIL at %lld: expected close[1]/time[1]/time/open %g/%lld/%lld/%g,"
                 " got %g/%lld/%lld/%g\n", row, static_cast<long long>(bar), want.previous_close,
                 static_cast<long long>(want.previous_time), static_cast<long long>(want.time),
                 want.opening_price, got.previous_close, static_cast<long long>(got.previous_time),
                 static_cast<long long>(got.time), got.opening_price);
}

bool check(const char* row, bool calendar, bool friday_closed) {
    const auto chart = make_chart(friday_closed);
    const int last = friday_closed ? 24 : 25;  // Thursday 25th or Friday 26th.
    const Stamp february = at(-3, 20), march = at(last, 20), april = at(58, 20);
    Month host;
    if (!run(host, chart, static_cast<int>(chart.bars.size()), calendar, row)) return false;

    // The measured reading opens the month on the night of its first trading day.
    // Its close on the first, middle and last bar is already the next month's open.
    clock_at(host, row, february, 0, february, march);
    clock_at(host, row, at(10, 11), 10, february, march);
    clock_at(host, row, at(last, 12, 45), last, february, march);
    clock_at(host, row, march, 28, march, april);
    clock_at(host, row, at(last + 1, 4), 28, march, april);
    clock_at(host, row, at(39, 11), 39, march, april);
    clock_at(host, row, at(58, 12, 45), 58, march, april);

    // The measured reading confirms on the last day bar. Each requested open
    // price identifies the night bar that actually entered the aggregate.
    const Request january{price(-32, 4), at(-63, 20), at(-32, 20), price(-31, 0)};
    const Request feb{price(-3, 4), at(-32, 20), february, price(0, 0)};
    const Request mar{price(last, 4), february, march, price(28, 0)};
    request_at(host, row, at(last, 12, 30), january);
    request_at(host, row, at(last, 12, 45), feb);
    request_at(host, row, march, feb);
    request_at(host, row, at(58, 12, 30), feb);
    request_at(host, row, at(58, 12, 45), mar);
    request_at(host, row, april, mar);

    // In the measured reading the calendar supplies the close even before
    // the chart has printed the rest of the month.
    if (calendar) {
        Month prefix;
        if (!run(prefix, chart, chart.through_first_night, true, row)) return false;
        clock_at(prefix, row, february, 0, february, march);
    }
    return true;
}

}  // namespace

int main() {
    // The measured reading uses the same rule with an open or a closed Friday.
    if (!check("closed Friday", true, true) || !check("open Friday", true, false)
        || !check("open Friday from the session", false, false)) return 1;
    return failures == 0 ? 0 : 1;
}
