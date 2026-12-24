#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// A night belongs to the trading date of the day part that follows it: in the week, over a
// weekend and over a day off, however many parts the night and the day have, and whether
// or not the night runs over midnight. The rule was recorded on TradingView for one night
// and one day part (the test of a night leg's trading day). A break between two day parts
// changes no trading date, so every market here reads the same. The dates, the hours and
// the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, step = 15 * minute, day_ms = 1440 * minute;
constexpr double not_stated = std::numeric_limits<double>::quiet_NaN();

// Dates of 2001 as day numbers. 19 March and 2, 9, 16 and 23 April are Mondays.
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2001, month, day); }

struct Zone {
    const char* name;
    int hours_east;
};

// The first and the last bar of a part, as hours and minutes.
struct Part {
    int first, last;
};

struct Market {
    const char* name;
    const char* hours;
    const char* without_night;  // the hours of a date whose night does not trade
    const char* like;           // one night over midnight and one day part, for the same bars
    std::vector<Part> night, day;
    int closes;                 // the end of the last day part
    bool joined = false;        // one session: its night opens on the date before, a Sunday too
};

const std::vector<Market> markets{
    {"one day part", "1500-0500,0845-1345", "0845-1345", nullptr, {{1500, 445}}, {{845, 1330}}, 1345},
    {"two day parts", "1500-0500,0845-1100,1200-1345", "0845-1100,1200-1345", "1500-0500,0845-1345",
     {{1500, 445}}, {{845, 1045}, {1200, 1330}}, 1345},
    {"three day parts", "1500-0500,0845-0930,0945-1100,1200-1345", "0845-0930,0945-1100,1200-1345",
     "1500-0500,0845-1345", {{1500, 445}}, {{845, 915}, {945, 1045}, {1200, 1330}}, 1345},
    {"a night that ends before midnight, one day part", "2100-2300,0900-1500", "0900-1500",
     "2100-0100,0900-1500", {{2100, 2245}}, {{900, 1445}}, 1500},
    {"a night that ends before midnight, two day parts", "2100-2300,0900-1130,1330-1500",
     "0900-1130,1330-1500", "2100-0100,0900-1500", {{2100, 2245}}, {{900, 1115}, {1330, 1445}}, 1500},
    {"a night marked with its date, two day parts", "2100F-2300F,0900-1130,1330-1500",
     "0900-1130,1330-1500", "2100-0100,0900-1500", {{2100, 2245}}, {{900, 1115}, {1330, 1445}}, 1500},
    {"a night of two parts, two day parts", "2000-2200,2230-0100,0900-1130,1330-1500",
     "0900-1130,1330-1500", "2000-0100,0900-1500", {{2000, 2145}, {2230, 45}}, {{900, 1115}, {1330, 1445}}, 1500},
    {"a night and a day joined by U", "1900-0745U0830-1330", nullptr, nullptr, {{1900, 730}}, {{830, 1315}}, 1330,
     true},
};

constexpr const char* periods[]{"D", "W", "M"};
constexpr std::size_t period_count = 3;

std::vector<std::string> names() {
    std::vector<std::string> all{"time", "trading date", "average"};
    for (const std::string period : periods)
        for (const char* what : {" is new", " opens", " closes", " bars", " bar's time", " bar's open",
                                 " bar's high", " bar's low", " bar's close", " bar's volume"})
            all.push_back(period + what);
    return all;
}

using Rows = std::vector<std::vector<double>>;

// The market's trading dates, and the bars from the night before 19 March to 16 April.
class Feed {
public:
    std::vector<Bar> bars;
    Rows stated;  // what the script has to read on each bar, as far as the dates say it

    Feed(const Market& market, const Zone& zone) : market_(market), zone_(zone) {
        for (auto date = on(2, 26); date <= on(5, 4); ++date) {
            const auto weekday = (date + 4) % 7;  // 0 = Sunday
            const bool off = !market.joined && (date == on(3, 28) || date == on(3, 30) || date == on(4, 9));
            if (weekday != 0 && weekday != 6 && !off) dates_.push_back(date);
        }
        for (std::size_t k = 0; k < dates_.size(); ++k) {
            if (dates_[k] < on(3, 19) || dates_[k] > on(4, 16)) continue;
            for (const auto& part : market.night) trade(night_of(k), part, k);
            for (const auto& part : market.day) trade(dates_[k], part, k);
        }
        for (std::size_t i = 0; i < bars.size(); ++i) stated.push_back(row(i));
    }

    Stamp at(Stamp date, int hhmm) const {
        return (date * 1440 + (hhmm / 100 - zone_.hours_east) * 60 + hhmm % 100) * minute;
    }
    std::size_t bar_at(Stamp time) const {
        return static_cast<std::size_t>(std::find_if(bars.begin(), bars.end(),
            [&](const Bar& bar) { return bar.timestamp == time; }) - bars.begin());
    }
    // The bars of each day, week or month as one bar.
    std::vector<Bar> whole(std::size_t unit) const {
        std::vector<Bar> all;
        for (std::size_t i = 0; i < bars.size(); ++i) {
            if (!i || period(dated_[i], unit) != period(dated_[i - 1], unit)) {
                all.push_back(bars[i]);
                continue;
            }
            auto& last = all.back();
            last.high = std::max(last.high, bars[i].high);
            last.low = std::min(last.low, bars[i].low);
            last.close = bars[i].close;
            last.volume += bars[i].volume;
        }
        return all;
    }

private:
    Stamp night_of(std::size_t k) const { return market_.joined ? dates_[k] - 1 : dates_[k - 1]; }
    Stamp opening(std::size_t k) const { return at(night_of(k), market_.night.front().first); }

    // Prices that move, so a requested bar shows which bars it holds.
    void trade(Stamp date, const Part& part, std::size_t k) {
        const auto price = [](std::size_t i) { return 100 + static_cast<double>(i * 37 % 101) / 4; };
        const auto last = at(part.last < part.first ? date + 1 : date, part.last);
        for (auto time = at(date, part.first); time <= last; time += step) {
            const auto i = bars.size();
            const double open = price(i), close = price(i + 1);
            bars.push_back({open, std::max(open, close) + 0.5, std::min(open, close) - 0.5, close,
                            static_cast<double>(1 + i % 7), time});
            dated_.push_back(k);
        }
    }

    // The day, the week from Monday on, or the month of a trading date.
    Stamp period(std::size_t k, std::size_t unit) const {
        if (unit == 0) return dates_[k];
        if (unit == 1) return (dates_[k] + 3) / 7;
        return native_calendar::native_civil_date(dates_[k]).month;
    }

    std::vector<double> row(std::size_t i) const {
        const auto k = dated_[i];
        std::vector<double> all{static_cast<double>(bars[i].timestamp), static_cast<double>(dates_[k] * day_ms),
                                not_stated};
        for (std::size_t unit = 0; unit < period_count; ++unit) {
            auto first = k, next = k + 1;
            while (first > 0 && period(first - 1, unit) == period(k, unit)) --first;
            while (period(next, unit) == period(k, unit)) ++next;
            const bool is_new = i && period(dated_[i - 1], unit) != period(k, unit);
            // On an intraday chart a week and a month close where the next one opens.
            const auto closes = unit == 0 ? at(dates_[k], market_.closes) : opening(next);
            all.insert(all.end(), {double(is_new), static_cast<double>(opening(first)), static_cast<double>(closes),
                                   not_stated, not_stated, not_stated, not_stated, not_stated, not_stated, not_stated});
        }
        return all;
    }

    const Market& market_;
    const Zone& zone_;
    std::vector<Stamp> dates_;
    std::vector<std::size_t> dated_;  // for each bar the place of its trading date in `dates_`
};

class Chart final : public source::PineStrategyHost {
public:
    Rows reads;                           // what the script sees at the end of each bar
    std::vector<Bar> done[period_count];  // the requested bars, in their order

    Chart(const char* hours, const Zone& zone) {
        set_syminfo_timezone(zone.name);
        set_syminfo_session(hours);
        // Requested bars that opened before this start are left out. March opened before
        // the first bar.
        set_syminfo_metadata("security_range_start_ms", static_cast<double>(on(2, 1) * day_ms));
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < period_count; ++i)
            register_security_eval(static_cast<int>(i), periods[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) done[id].push_back(bar);
    }
    void on_source_bar(const Bar& bar) override {
        const auto time = bar.timestamp;
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        std::vector<double> row{static_cast<double>(time), static_cast<double>(pine_time_tradingday_calendar(time)),
                                average_.compute(bar.close, bar.volume, time, tz, hours)};
        for (std::size_t i = 0; i < period_count; ++i) {
            const auto got = done[i].empty() ? Bar{} : done[i].back();
            const bool is_new = before_ && tf_change(before_, time, periods[i], tz, hours);
            row.insert(row.end(), {
                double(is_new),
                static_cast<double>(pine_time(time, periods[i], "", "", session_timeframe(), tz, hours)),
                static_cast<double>(pine_time_close(time, periods[i], "", "", session_timeframe(), tz, hours)),
                static_cast<double>(done[i].size()), static_cast<double>(got.timestamp), got.open, got.high, got.low,
                got.close, got.volume});
        }
        before_ = time;
        reads.push_back(std::move(row));
    }

    ta::VWAP average_;
    Stamp before_ = 0;
};

// The three days off. The night before each of them trades, and the date after it has no
// other night.
bool list_days_off(Chart& chart, const Market& market) {
    bool ok = true;
    for (const int date : {20010328, 20010330, 20010409}) ok &= chart.add_session_holiday(date);
    for (const int date : {20010329, 20010402, 20010410})
        ok &= chart.add_session_correction(date, market.without_night);
    return ok;
}

// All bars at once, or a live run from the bar `live` on. Whether it took every bar.
template <class Host>
bool play(const std::string& name, Host& chart, const std::vector<Bar>& bars, std::size_t live = 0,
          const char* frame = "15") {
    bool ok = live < bars.size();
    if (!live) {
        chart.run(bars.data(), static_cast<int>(bars.size()), frame, frame);
        ok = ok && !chart.last_run_status() && chart.last_error().empty();
    } else {
        ok = ok && chart.stream_begin(bars.data(), static_cast<int>(live), "15", "15");
        for (auto i = live; ok && i < bars.size(); ++i) ok = chart.stream_push_bar(bars[i]);
        ok = ok && chart.stream_end(false);
    }
    if (ok && chart.reads.size() == bars.size()) return true;
    std::cerr << "FAIL " << name << ": expected " << bars.size() << " bars without an error, got "
              << chart.reads.size() << ", '" << chart.last_error() << "'\n";
    return false;
}

// Every value that differs is named once, with its first bar.
bool same(const std::string& name, const Rows& got, const Rows& want) {
    const auto columns = names();
    bool ok = true;
    for (std::size_t k = 0; k < columns.size(); ++k) {
        std::size_t differing = 0, first = 0;
        for (std::size_t i = 0; i < want.size(); ++i) {
            if (std::isnan(want[i][k]) || got[i][k] == want[i][k]) continue;
            if (!differing++) first = i;
        }
        if (!differing) continue;
        ok = false;
        std::cerr << "FAIL " << name << ": '" << columns[k] << "' differs on " << differing << " bars, first on bar "
                  << first << " of " << static_cast<Stamp>(got[first][0]) << ": expected "
                  << std::to_string(want[first][k]) << ", got " << std::to_string(got[first][k]) << '\n';
    }
    return ok;
}

// Each requested bar holds the bars of its trading dates, and a day opens with the first of
// them. The last week and the last month have not ended.
bool requested(const std::string& name, const Chart& chart, const Feed& feed) {
    bool ok = true;
    for (std::size_t unit = 0; unit < period_count; ++unit) {
        const auto want = feed.whole(unit);
        const auto& got = chart.done[unit];
        const auto count = want.size() - (unit != 0);
        if (got.size() != count) {
            std::cerr << "FAIL " << name << ": expected " << count << " requested bars of '" << periods[unit]
                      << "', got " << got.size() << '\n';
            ok = false;
            continue;
        }
        for (std::size_t i = 0; i < count; ++i) {
            const auto &a = got[i], &b = want[i];
            const bool opens = unit != 0 || a.timestamp == b.timestamp;
            if (opens && a.open == b.open && a.high == b.high && a.low == b.low && a.close == b.close
                && a.volume == b.volume) continue;
            std::cerr << "FAIL " << name << ": requested bar " << i << " of '" << periods[unit] << "': expected "
                      << b.timestamp << ' ' << b.open << ' ' << b.high << ' ' << b.low << ' ' << b.close << ' '
                      << b.volume << ", got " << a.timestamp << ' ' << a.open << ' ' << a.high << ' ' << a.low << ' '
                      << a.close << ' ' << a.volume << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

bool check(const Market& market, const Zone& zone) {
    const Feed feed(market, zone);
    const auto name = std::string(market.name) + ", " + zone.name;

    // Only the bars show the days off.
    Chart whole(market.hours, zone);
    if (!play(name, whole, feed.bars)) return false;
    bool ok = same(name, whole.reads, feed.stated);
    ok &= requested(name, whole, feed);
    // A chart that begins with the day part of a Wednesday or of a Monday says of its first
    // day, week and month what the whole one does: a Monday and its week opened on the evening
    // before the weekend.
    const std::pair<const char*, Stamp> later[]{{"a Wednesday", on(3, 21)}, {"a Monday", on(3, 26)}};
    for (const auto& [day, date] : later) {
        const auto first = static_cast<std::ptrdiff_t>(feed.bar_at(feed.at(date, 900)));
        Chart rest(market.hours, zone);
        const auto part = name + ", from " + day + " on";
        ok &= play(part, rest, std::vector<Bar>(feed.bars.begin() + first, feed.bars.end()))
            && same(part, rest.reads, Rows(feed.stated.begin() + first, feed.stated.end()));
    }
    if (market.like) {
        Chart like(market.like, zone);
        const auto beside = name + ", beside one night and one day part";
        ok &= play(beside, like, feed.bars) && same(beside, whole.reads, like.reads);
    }

    // The lists name them. A live run says the same as the run over all bars.
    Chart listed(market.hours, zone);
    const auto by_list = name + ", days off by list";
    if ((!market.joined && !list_days_off(listed, market)) || !play(by_list, listed, feed.bars)) {
        std::cerr << "FAIL " << by_list << ": expected a run with its lists\n";
        return false;
    }
    ok &= same(by_list, listed.reads, feed.stated);
    ok &= requested(by_list, listed, feed);

    // Before the night of 6 April only later bars tell that this night opens the next week,
    // and so it is with the one of 29 March. A live run can't name those two ends yet.
    auto known = listed.reads;
    const auto columns = names();
    const auto last_night = feed.bar_at(feed.at(on(4, 6), market.night.front().first));
    for (std::size_t k = 0; !market.joined && k < columns.size(); ++k)
        if (columns[k] == "W closes" || columns[k] == "M closes")
            for (std::size_t i = 0; i < last_night; ++i) known[i][k] = not_stated;
    const struct {
        const char* name;
        Stamp time;
    } starts[]{
        {"the day part before a day off", feed.at(on(3, 27), market.day.front().first)},
        {"the night before a day off", feed.at(on(3, 29), market.night.front().first) + 3 * step},
        {"the day part before a weekend and a day off", feed.at(on(4, 6), market.day.front().first)},
    };
    for (const auto& start : starts) {
        Chart live(market.hours, zone);
        const auto from = name + ", live from " + start.name;
        ok &= (market.joined || list_days_off(live, market))
            && play(from, live, feed.bars, feed.bar_at(start.time)) && same(from, live.reads, known);
    }
    return ok;
}

class HourChart final : public source::PineStrategyHost {
public:
    std::vector<int> reads;  // how many requested hours are complete at the end of each bar

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "60", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool complete) override { count_ += complete; }
    void on_source_bar(const Bar&) override { reads.push_back(count_); }

    int count_ = 0;
};

class DayChart final : public source::PineStrategyHost {
public:
    std::vector<Stamp> opens;

private:
    void on_source_bar(const Bar& bar) override { opens.push_back(bar.timestamp); }
};

// The day of 21 March has hours of its own, with a night and an early end at 10:45. The hour
// from 10:00 on ends there. A live run knows it from the list, with the bar of 10:30. Its night
// opens on the evening before, as on any other day: there a daily chart's bar of that date begins.
bool early_end(const Zone& zone) {
    const auto at = [&](int day, int hhmm) {
        return (on(3, day) * 1440 + (hhmm / 100 - zone.hours_east) * 60 + hhmm % 100) * minute;
    };
    const std::pair<Stamp, Stamp> parts[]{
        {at(19, 2100), at(19, 2245)}, {at(20, 900), at(20, 1115)}, {at(20, 1330), at(20, 1445)},
        {at(20, 2100), at(20, 2245)}, {at(21, 900), at(21, 1030)}, {at(21, 2100), at(21, 2245)}};
    std::vector<Bar> bars;
    std::size_t last = 0;  // the bar of 10:30
    for (const auto& [from, to] : parts)
        for (auto time = from; time <= to; time += step) {
            if (time == at(21, 1030)) last = bars.size();
            bars.push_back({100, 101, 99, 100, 1, time});
        }
    bool ok = true;
    for (const std::size_t live : {std::size_t{0}, last - 1}) {
        const auto name = std::string("a day with an early end, ") + zone.name + (live ? ", live" : "");
        HourChart chart;
        chart.set_syminfo_timezone(zone.name);
        chart.set_syminfo_session("2100-2300,0900-1130,1330-1500");
        if (!chart.add_session_correction(20010321, "2100-2300,0900-1045") || !play(name, chart, bars, live)) {
            std::cerr << "FAIL " << name << ": expected a run with its list\n";
            ok = false;
            continue;
        }
        const int got = chart.reads[last] - chart.reads[last - 1];
        if (got == 1) continue;
        std::cerr << "FAIL " << name << ": expected one hour that ends with the bar of 10:30, got " << got << '\n';
        ok = false;
    }

    DayChart days;
    days.set_syminfo_timezone(zone.name);
    days.set_syminfo_session("2100-2300,0900-1130,1330-1500");
    const bool listed = days.add_session_correction(20010321, "2100-2300,0900-1045");
    if (listed) days.run(bars.data(), static_cast<int>(bars.size()), "15", "D");
    const auto got = days.opens.size() > 1 ? days.opens[1] : 0;
    if (listed && days.last_error().empty() && got == at(20, 2100)) return ok;
    std::cerr << "FAIL a day with an early end, " << zone.name << ", a daily chart: expected its second bar at "
              << at(20, 2100) << ", got " << got << ", '" << days.last_error() << "'\n";
    return false;
}

// On a daily chart Monday's bar is stamped on Friday's evening, where its night opens. Friday,
// 30 March, is off or ends at 11:30 by the list. That evening still counts for Monday: the bar
// belongs to the next week and to April, in the time functions and in a request.
bool evening_of_a_listed_friday(const Zone& zone) {
    const auto at = [&](Stamp date, int hhmm) {
        return (date * 1440 + (hhmm / 100 - zone.hours_east) * 60 + hhmm % 100) * minute;
    };
    const auto opens = [&](Stamp date) { return at((date + 3) % 7 ? date - 1 : date - 3, 2100); };
    const auto closes = [&](Stamp date) { return at(date, date == on(3, 30) ? 1130 : 1500); };
    bool ok = true;
    for (const bool off : {true, false}) {
        const auto name = std::string(off ? "a Friday off, " : "a short Friday, ") + zone.name;
        std::vector<Stamp> dates;
        for (auto date = on(2, 26); date <= on(5, 4); ++date)
            if ((date + 3) % 7 < 5 && !(off && date == on(3, 30))) dates.push_back(date);

        // From 19 March to Monday, 9 April. A week and a month end with their last date.
        std::vector<Bar> bars;
        Rows want;
        std::vector<double> ended(period_count), last(period_count, not_stated);
        for (std::size_t k = 0; k < dates.size(); ++k) {
            if (dates[k] < on(3, 19) || dates[k] > on(4, 9)) continue;
            const double price = 100 + static_cast<double>(bars.size());
            std::vector<double> row(names().size(), not_stated);
            for (std::size_t unit = 1; unit < period_count; ++unit) {
                const auto period = [&](std::size_t n) -> Stamp {
                    return unit == 1 ? (dates[n] + 3) / 7 : native_calendar::native_civil_date(dates[n]).month;
                };
                auto from = k, to = k;
                while (from > 0 && period(from - 1) == period(k)) --from;
                while (period(to + 1) == period(k)) ++to;
                if (to == k) {
                    ++ended[unit];
                    last[unit] = price;
                }
                // The columns of names(): is new, opens, closes, bars and the bar's close.
                const auto column = 3 + 10 * unit;
                row[column] = static_cast<double>(!bars.empty() && from == k);
                row[column + 1] = static_cast<double>(opens(dates[from]));
                row[column + 2] = static_cast<double>(closes(dates[to]));
                row[column + 3] = ended[unit];
                row[column + 8] = last[unit];
            }
            want.push_back(row);
            bars.push_back({price, price, price, price, 1, opens(dates[k])});
        }

        Chart chart("2100-2300,0900-1130,1330-1500", zone);
        const bool listed = off ? chart.add_session_holiday(20010330)
                                : chart.add_session_correction(20010330, "2100-2300,0900-1130");
        if (!listed) std::cerr << "FAIL " << name << ": expected a run with its list\n";
        ok &= listed && play(name, chart, bars, 0, "D") && same(name, chart.reads, want);
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Zone& zone : {Zone{"UTC", 0}, Zone{"Asia/Tokyo", 9}}) {
        for (const auto& market : markets) ok &= check(market, zone);
        ok &= early_end(zone);
        ok &= evening_of_a_listed_friday(zone);
    }
    return ok ? 0 : 1;
}
