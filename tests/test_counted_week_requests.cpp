// A request of several weeks or months counts them as time() does: weeks in each
// year from its first Monday, and the days before that Monday belong to December's
// last period, which can hold fewer weeks; months in each year from January. So it
// does where a run also has the symbol's own daily bars, or finer bars beside a
// daily chart. time() reads the same opening inside and outside the request, also
// for a single week or month. Prices and closed days are made up.
#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp hour = 3'600'000, day = 24 * hour;
constexpr char other[] = "TEST:OTHER";
constexpr double apart = 10'000;  // Added to every price of the other symbol.

// Days since 1970-01-01.
Stamp on(int year, int month, int date) {
    return native_calendar::native_civil_days(year, month, date);
}

struct Case {
    const char* name;
    const char* timeframe;
    std::vector<Stamp> firsts;  // The first date of each period. The last one ends the chart.
    std::vector<Stamp> closed;  // Weekdays without a session, unless all days trade.
};

struct Hours {
    const char* session;
    Stamp opens, closes;  // From midnight of the trading date.
};

enum class Days { all, holidays, listed };
enum class Beside { nothing, daily_bars, hourly_bars };  // What the run has beside its chart.

struct Reader final : source::PineStrategyHost {
    struct Value {
        Stamp opened = 0, asked = 0;  // The requested bar's time, and time(<its period>) there.
        double open = 0, close = 0;
        bool operator==(const Value& v) const {
            return opened == v.opened && asked == v.asked && open == v.open && close == v.close;
        }
    };
    struct Row {
        Stamp at, asked;  // The chart bar's time, and time(<the period>) there.
        std::array<Value, 3> sites;
    };
    std::vector<Row> rows;

    Reader(const std::string& tf, bool lookahead) : timeframe(tf), ahead(lookahead) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, timeframe, input_tf_, ahead, false);
        register_security_eval(1, other, timeframe, input_tf_, ahead, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool) override { read(site, bar); }
    void on_source_bar(const Bar& bar) override {
        if (!cursor) cursor.emplace(make_runtime_security_cursor(timeframe, ahead, false, false, false));
        const auto index = static_cast<std::uint64_t>(rows.size());
        cursor->feed({bar, index, index + 1}, [&](const Bar& requested, bool) {
            source::PineRuntimeSecurityScope scope(*this, *cursor);
            read(2, requested);
        }, [] {});
        rows.push_back({bar.timestamp, opening(bar.timestamp), now});
    }

private:
    std::string timeframe;
    bool ahead;
    std::array<Value, 3> now{};
    std::optional<source::PineRuntimeSecurityCursor> cursor;

    Stamp opening(Stamp at) const {
        return pine_time(at, timeframe, "", "", session_timeframe(), syminfo_.timezone, syminfo_.session);
    }
    void read(int site, const Bar& bar) {
        now.at(static_cast<std::size_t>(site)) = {bar.timestamp, opening(bar.timestamp), bar.open, bar.close};
    }
};

std::ostream& operator<<(std::ostream& out, const Reader::Value& v) {
    return out << v.opened << '/' << v.asked << '/' << v.open << '/' << v.close;
}

struct Period {
    Bar bar;           // Its opening, its first price and its last one.
    Stamp end;         // Where its last session ends.
    std::size_t last;  // Its last chart bar.
};

bool check(const Case& c, const Hours& hours, const std::string& chart, Days days, Beside beside, bool ahead) {
    const std::string name = std::string(c.name) + ", " + c.timeframe + " on " + chart + ", " + hours.session
        + (days == Days::all ? "" : days == Days::holidays ? ", holidays" : ", listed days")
        + (beside == Beside::nothing ? "" : beside == Beside::daily_bars ? ", with daily bars" : ", with hourly bars")
        + (ahead ? ", lookahead" : "");
    const auto opening = [&](Stamp date) { return date * day + hours.opens; };
    const auto ending = [&](Stamp date) { return date * day + hours.closes; };
    // Monday to Friday, one week past the chart's end, so that a list also holds
    // the opening after the last period.
    std::vector<Stamp> dates;
    for (Stamp d = c.firsts.front(); d < c.firsts.back() + 7; ++d) {
        const bool closed = days != Days::all && std::find(c.closed.begin(), c.closed.end(), d) != c.closed.end();
        if ((d + 3) % 7 < 5 && !closed) dates.push_back(d);
    }

    std::vector<Bar> bars, daily, hourly;
    std::vector<Period> periods;
    std::vector<std::size_t> holder;  // The period that holds each chart bar.
    for (const Stamp date : dates) {
        if (date >= c.firsts.back()) break;
        const bool opens = periods.empty() || date >= c.firsts[periods.size()];
        // An hourly chart has the first and the last hour of each day.
        const Stamp last_hour = opening(date) + (hours.closes - hours.opens - 1) / hour * hour;
        std::vector<Stamp> stamps{opening(date)};
        if (chart == "60") stamps.push_back(last_hour);
        const double count = static_cast<double>(stamps.size());
        const double low = 100 + 2 * static_cast<double>(bars.size()), high = low + 2 * count - 1;
        daily.push_back({low, high, low, high, count, opening(date)});
        hourly.push_back({low, low, low, low, 1, opening(date)});
        hourly.push_back({high, high, high, high, 1, last_hour});
        for (const Stamp at : stamps) {
            const double price = 100 + 2 * static_cast<double>(bars.size());
            bars.push_back({price, price + 1, price, price + 1, 1, at});
            if (opens && at == stamps.front()) periods.push_back({bars.back(), 0, 0});
            Period& period = periods.back();
            period.bar.high = period.bar.close = price + 1;
            period.end = ending(date);
            period.last = bars.size() - 1;
            holder.push_back(periods.size() - 1);
        }
    }
    std::vector<Bar> others;
    std::vector<Stamp> ends;
    for (const Period& period : periods) {
        others.push_back(period.bar);
        Bar& bar = others.back();
        for (double* price : {&bar.open, &bar.high, &bar.low, &bar.close}) *price += apart;
        ends.push_back(period.end);
    }

    Reader reader(c.timeframe, ahead);
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session(hours.session);
    bool ready = reader.set_symbol_facts(other, "timezone", "UTC")
        && reader.set_symbol_facts(other, "session", hours.session);
    if (days == Days::holidays) {
        for (const Stamp closed : c.closed) {
            const auto date = native_calendar::native_civil_date(closed);
            const int key = static_cast<int>(date.year * 10000 + date.month * 100 + date.day);
            ready = ready && strategy_add_syminfo_session_holiday(static_cast<BacktestEngine*>(&reader), key) == 0
                && reader.set_symbol_facts(other, "session_holidays", std::to_string(key));
        }
    } else if (days == Days::listed) {
        std::vector<std::pair<Stamp, Stamp>> list;
        std::string text;
        for (const Stamp date : dates) {
            list.emplace_back(opening(date), ending(date));
            text += std::to_string(opening(date)) + ',' + std::to_string(ending(date)) + '\n';
        }
        ready = ready && reader.set_symbol_calendar(list) && reader.set_symbol_facts(other, "session_calendar", text);
    }
    ready = ready && reader.set_symbol_feed(other, c.timeframe, others.data(), ends.data(),
                                            static_cast<int>(others.size()));
    if (beside == Beside::daily_bars)
        ready = ready && reader.set_native_security_feed("D", daily.data(), static_cast<int>(daily.size()));
    if (beside == Beside::hourly_bars)
        ready = ready && reader.set_aux_security_feed(hourly.data(), static_cast<int>(hourly.size()), "60");
    if (!ready) {
        std::cerr << name << " NOT COMPARED: expected days and bars accepted, got '" << reader.last_error() << "'\n";
        return false;
    }
    reader.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    if (reader.last_run_status() || !reader.last_error().empty() || reader.rows.size() != bars.size()) {
        std::cerr << name << " NOT COMPARED: expected status 0, no error, " << bars.size() << " bars; got "
                  << reader.last_run_status() << ", '" << reader.last_error() << "', "
                  << reader.rows.size() << " bars\n";
        return false;
    }

    constexpr const char* sites[] = {"own symbol", "other symbol", "worked out in the run"};
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto& got = reader.rows[i];
        const Period& period = periods[holder[i]];
        if (got.at != bars[i].timestamp) {
            std::cerr << name << " NOT COMPARED: expected bar " << bars[i].timestamp << ", got " << got.at << '\n';
            return false;
        }
        if (got.asked != period.bar.timestamp) {
            std::cerr << name << " FAIL at " << got.at << ": expected time() on the chart "
                      << period.bar.timestamp << ", got " << got.asked << '\n';
            return false;
        }
        // With lookahead a period is read from its first chart bar on, else from its last one.
        const std::size_t shown = holder[i] + (ahead || i == period.last ? 1 : 0);
        for (std::size_t site = 0; site < got.sites.size(); ++site) {
            Reader::Value want;
            if (shown > 0) {
                const Bar& bar = periods[shown - 1].bar;
                const double shift = site == 1 ? apart : 0;
                want = {bar.timestamp, bar.timestamp, bar.open + shift, bar.close + shift};
            }
            if (got.sites[site] == want) continue;
            std::cerr << name << ", " << sites[site] << " FAIL at " << got.at
                      << ": expected time/time()/open/close " << want << ", got " << got.sites[site] << '\n';
            return false;
        }
    }
    return true;
}
}  // namespace

int main() {
    // First Mondays: 2 January 2023, 1 January 2024, 6 January 2025.
    const std::vector<Case> cases = {
        // 16 and 30 December lie 350 and 364 days, 50 and 52 weeks, after 1 January. The
        // next first Monday is 6 January, so the last period holds one week.
        {"a late first Monday", "2W", {on(2024, 12, 16), on(2024, 12, 30), on(2025, 1, 6), on(2025, 1, 20)},
         {on(2024, 12, 25), on(2025, 1, 1)}},
        // 2 and 23 December lie 336 and 357 days, 48 and 51 weeks, after 1 January. Two
        // weeks are left before 6 January.
        {"a late first Monday", "3W", {on(2024, 12, 2), on(2024, 12, 23), on(2025, 1, 6), on(2025, 1, 27)},
         {on(2024, 12, 25), on(2025, 1, 1)}},
        // 18 December lies 350 days, 50 weeks, after 2 January. The next first Monday is
        // 1 January, two full weeks later.
        {"a first Monday on the 1st", "2W", {on(2023, 12, 18), on(2024, 1, 1), on(2024, 1, 15), on(2024, 1, 29)},
         {on(2023, 12, 25), on(2024, 1, 1)}},
        // 4 and 25 December lie 336 and 357 days, 48 and 51 weeks, after 2 January. One
        // week is left before 1 January.
        {"a first Monday on the 1st", "3W", {on(2023, 12, 4), on(2023, 12, 25), on(2024, 1, 1), on(2024, 1, 22)},
         {on(2023, 12, 25), on(2024, 1, 1)}},
        // A quarter that begins on a Sunday, and one whose first day can be closed.
        {"quarters", "3M", {on(2023, 10, 1), on(2024, 1, 1), on(2024, 4, 1)}, {on(2023, 12, 25), on(2024, 1, 1)}},
        // Two months are left before 1 January.
        {"five months", "5M", {on(2023, 6, 1), on(2023, 11, 1), on(2024, 1, 1), on(2024, 6, 1)},
         {on(2023, 12, 25), on(2024, 1, 1)}},
        // Two weeks and a month whose first day can be closed.
        {"single weeks", "W", {on(2023, 12, 18), on(2023, 12, 25), on(2024, 1, 1), on(2024, 1, 8)},
         {on(2023, 12, 25), on(2024, 1, 1)}},
        {"single months", "M", {on(2023, 12, 1), on(2024, 1, 1), on(2024, 2, 1)}, {on(2024, 1, 1)}},
    };
    // The second hours open on the evening before the trading date.
    const Hours sessions[] = {{"0930-1600", 9 * hour + hour / 2, 16 * hour}, {"1700-1600", -7 * hour, 16 * hour}};
    const std::string charts[] = {"D", "60"};
    bool ok = true;
    for (const auto& c : cases)
        for (const auto& hours : sessions)
            for (const std::string& chart : charts)
                for (const Days days : {Days::all, Days::holidays, Days::listed})
                    for (const Beside beside : {Beside::nothing, Beside::daily_bars, Beside::hourly_bars}) {
                        if (chart == "60" && beside == Beside::hourly_bars) continue;  // They are its own.
                        for (const bool ahead : {false, true}) ok &= check(c, hours, chart, days, beside, ahead);
                    }
    return ok ? 0 : 1;
}
