#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// The week and the month of a daily or a weekly bar, of the chart bars beside it (`bars_back`) and
// the ones beside those (`timeframe_bars_back`). A file can stamp such a bar at midnight, long
// before its hours. That moves none of these times. docs/pages/public-contract.md: "Weeks and
// months start at the first session that trades, so a week can start on Tuesday after a Monday
// holiday." Where bars are at hand, they show that session, elsewhere the hours name it. Over
// history, also with prices from shorter bars, and live. Dates and prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr int opens = 570, closes = 960;  // 09:30 and 16:00, in minutes from midnight UTC

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2026, month, day); }
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes) * 60'000; }

// From a Monday to a Friday. Two Mondays have no bar, and no list calls them off.
constexpr Stamp from = on(1, 5), until = on(3, 6);
constexpr Stamp weekday(Stamp date) { return ((date - from) % 7 + 7) % 7; }  // 0 is a Monday
constexpr bool has_bar(Stamp date) {
    return date >= from && date <= until && weekday(date) < 5 && date != on(1, 19) && date != on(2, 16);
}

enum Unit { Week, Month, Day };
constexpr const char* timeframes[]{"W", "M", "D"};

// The first date of the week or the month that holds `date`, and that of the next one.
Stamp first_of(Unit unit, Stamp date) {
    return unit == Week ? date - weekday(date) : date + 1 - native_calendar::native_civil_date(date).day;
}
Stamp next_of(Unit unit, Stamp date) {
    return first_of(unit, first_of(unit, date) + (unit == Week ? 7 : 31));
}

struct Answer {
    Stamp open, close;
    bool changed;
};

// The week or the month that holds `date`: from its first weekday to its last one, or with
// `by_bars` from its first date that has a bar.
Answer period(Unit unit, Stamp date, bool by_bars) {
    auto open = first_of(unit, date), close = next_of(unit, date) - 1;
    const auto last = close;
    while (weekday(open) > 4) ++open;
    while (weekday(close) > 4) --close;
    for (auto shown = open; by_bars && shown <= last; ++shown) {
        if (!has_bar(shown)) continue;
        open = shown;
        break;
    }
    return {at(open, opens), at(close, closes), false};
}

struct Question {
    Unit unit;
    bool plain;  // time(), time_close() and timeframe.change() without an offset
    int bars_back, periods_back;
};

std::vector<Question> questions(bool weekly) {
    std::vector<Question> all;
    for (const Unit unit : {Week, Month}) {
        if (weekly && unit == Week) continue;  // The chart's own timeframe shows its stamps.
        all.push_back({unit, true, 0, 0});
        for (const int bars : {-1, 0, 1})
            for (const int periods : {-1, 0, 1}) all.push_back({unit, false, bars, periods});
    }
    return all;
}

// `dates` are the first dates of the chart bars.
Answer expected(const Question& asked, const std::vector<Stamp>& dates, std::size_t bar) {
    if (asked.plain) {
        auto want = period(asked.unit, dates[bar], false);
        want.changed = bar > 0 && first_of(asked.unit, dates[bar]) != first_of(asked.unit, dates[bar - 1]);
        return want;
    }
    if (asked.bars_back > 0 && bar == 0) return {na<Stamp>(), na<Stamp>(), false};
    // The bar behind the last one is that of the next Monday.
    auto date = asked.bars_back > 0 ? dates[bar - 1] : asked.bars_back == 0 ? dates[bar]
        : bar + 1 < dates.size() ? dates[bar + 1] : until + 3;
    if (asked.periods_back < 0) date = next_of(asked.unit, date);
    if (asked.periods_back > 0) date = first_of(asked.unit, date) - 1;
    return period(asked.unit, date, true);
}

class Reader final : public source::PineStrategyHost {
public:
    std::vector<std::vector<Answer>> reads;  // for each chart bar, one for each question

    explicit Reader(std::vector<Question> asked) : asked_(std::move(asked)) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600");
        set_syminfo_type("stock");
    }

private:
    void on_source_bar(const Bar& bar) override {
        const auto &zone = syminfo_.timezone, &hours = syminfo_.session, &chart = session_timeframe();
        const auto now = bar.timestamp;
        reads.emplace_back();
        for (const auto& [unit, plain, bars, periods] : asked_) {
            const std::string timeframe = timeframes[unit];
            if (plain)
                reads.back().push_back({pine_time(now, timeframe, "", "", chart, zone, hours),
                                        pine_time_close(now, timeframe, "", "", chart, zone, hours),
                                        tf_change(before_, now, timeframe, zone, hours)});
            else
                reads.back().push_back({pine_time_offset(now, bars, timeframe, "", "", periods, false),
                                        pine_time_offset(now, bars, timeframe, "", "", periods, true), false});
        }
        before_ = now;
    }

    std::vector<Question> asked_;
    Stamp before_ = na<Stamp>();
};

std::string text(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto date = native_calendar::native_civil_date(ms / 86'400'000);
    const auto minutes = ms / 60'000 % 1440;
    return std::to_string(date.year) + '-' + std::to_string(date.month) + '-' + std::to_string(date.day) + ' '
        + std::to_string(minutes / 60) + (minutes % 60 < 10 ? ":0" : ":") + std::to_string(minutes % 60);
}
std::string text(const Answer& answer) {
    return text(answer.open) + " to " + text(answer.close) + (answer.changed ? ", a change" : "");
}

enum Way { FromHistory, BesideRows, LiveOn };
constexpr const char* way_names[]{"over history", "beside rows of 30 minutes", "live from 18 February on"};

bool check(bool weekly, int stamp, Way way) {
    std::vector<Stamp> dates;
    std::vector<Bar> bars, rows;
    std::size_t known = 0;
    for (auto date = from; date <= until; ++date) {
        if (!has_bar(date)) continue;
        for (int time = opens; time < closes; time += 30) rows.push_back({100, 100, 100, 100, 1, at(date, time)});
        if (weekly && !dates.empty() && first_of(Week, dates.back()) == first_of(Week, date)) continue;
        dates.push_back(date);
        bars.push_back({100, 100, 100, 100, 1, at(date, stamp)});
        if (date < on(2, 18)) known = bars.size();
    }
    const std::string frame = weekly ? "1W" : "1D";
    const std::string name = "[" + frame + " stamped at " + (stamp ? "the opening" : "midnight") + ", "
        + way_names[way] + "]";
    const auto asked = questions(weekly);
    Reader reader(asked);
    bool ok = true;
    if (way == LiveOn) {
        ok = reader.stream_begin(bars.data(), static_cast<int>(known), frame, frame);
        for (auto i = known; ok && i < bars.size(); ++i) ok = reader.stream_push_bar(bars[i]);
        ok = ok && reader.stream_end(false);
    } else if (way == BesideRows) {
        ok = reader.set_chart_bars(bars.data(), static_cast<int>(bars.size()));
        if (ok) reader.run(rows.data(), static_cast<int>(rows.size()), "30", frame);
    } else {
        reader.run(bars.data(), static_cast<int>(bars.size()), frame, frame);
    }
    if (!ok || reader.last_run_status() != 0 || !reader.last_error().empty() || reader.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars without an error, got "
                  << reader.reads.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < asked.size(); ++i) {
        std::size_t wrong = 0;
        std::string first;
        for (std::size_t bar = 0; bar < bars.size(); ++bar) {
            const auto want = expected(asked[i], dates, bar);
            const auto& got = reader.reads[bar][i];
            const bool same = got.open == want.open && got.close == want.close && got.changed == want.changed;
            if (same || wrong++) continue;
            first = "bar "+ std::to_string(bar) + ", expected " + text(want) + ", got " + text(got);
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << " \"" << timeframes[asked[i].unit] << '"';
        if (!asked[i].plain)
            std::cerr << ", bars_back " << asked[i].bars_back << ", timeframe_bars_back " << asked[i].periods_back;
        std::cerr << ": " << wrong << " of " << bars.size() << " bars, first " << first << '\n';
    }
    return ok;
}

// The day and the week on a chart within the day, with the exchange's daily bars beside it. Of these
// docs/pages/mtf.md says: "each of them counts from the opening of its session, whatever stamp it carries". So
// time("D") is the opening of the chart bar's date and time("W") that of its week's Monday, and one chart bar, one
// day or one week on or back leads to such an opening, too. Recorded on TradingView for a share on a chart of 15
// minutes (test_time_bars_back_tapes.cpp).
struct Market {
    const char *zone, *hours;
    const char* regular;  // the regular hours behind early bars, or null
    int behind_utc;       // the exchange's midnight, in minutes behind that of UTC
    int opens, closes;    // of the chart, in minutes from midnight
    int stamp;            // of the daily bars, too
    int row, bar;         // the minutes of the run's rows and of a chart bar
};
constexpr Market markets[]{
    {"America/New_York", "0930-1600", nullptr, 300, 570, 960, -300, 60, 240},  // stamped at midnight UTC
    {"Asia/Tokyo", "0900-1500", nullptr, -540, 540, 900, 0, 5, 240},           // at midnight there
    {"UTC", "0600-1800", "0900-1500", 0, 360, 1080, 540, 30, 30},              // at the regular opening
};

bool check_within_the_day(const Market& market) {
    const auto local = [&](Stamp date, int minutes) { return at(date, minutes + market.behind_utc); };
    std::vector<Stamp> dates;  // of the chart bars
    std::vector<Bar> rows, days;
    for (auto date = from; date < from + 14; ++date) {
        if (!has_bar(date)) continue;
        for (int time = market.opens; time < market.closes; time += market.row) {
            rows.push_back({100, 100, 100, 100, 1, local(date, time)});
            if ((time - market.opens) % market.bar == 0) dates.push_back(date);
        }
        days.push_back({100, 100, 100, 100, 1, local(date, market.stamp)});
    }
    std::vector<Question> asked;
    for (const Unit unit : {Day, Week}) {
        asked.push_back({unit, true, 0, 0});
        for (const int step : {1, -1}) {
            asked.push_back({unit, false, step, 0});
            asked.push_back({unit, false, 0, step});
        }
    }
    Reader reader(asked);
    reader.set_syminfo_timezone(market.zone);
    reader.set_syminfo_session(market.hours);
    bool ok = reader.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    if (market.regular)
        ok = ok && reader.set_syminfo_string("session_kind", "extended")
            && reader.set_syminfo_string("extended_hours", market.hours)
            && reader.set_syminfo_string("regular_hours", market.regular);
    const auto row = std::to_string(market.row), chart = std::to_string(market.bar);
    if (ok) reader.run(rows.data(), static_cast<int>(rows.size()), row, chart);
    const auto name = "[" + chart + " from rows of " + row + ", " + market.zone + ' ' + market.hours
        + ", days stamped at minute " + std::to_string(market.stamp) + "]";
    if (!ok || reader.last_run_status() != 0 || !reader.last_error().empty() || reader.reads.size() != dates.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << dates.size() << " bars without an error, got "
                  << reader.reads.size() << ", '" << reader.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < asked.size(); ++i) {
        const auto& [unit, plain, bars_back, periods_back] = asked[i];
        for (std::size_t bar = 0; bar < dates.size(); ++bar) {
            Stamp want = na<Stamp>();  // no chart bar comes before the first one
            if (bars_back <= 0 || bar > 0) {
                // The bar behind the last one is that of the next Monday.
                auto date = bars_back > 0 ? dates[bar - 1] : bars_back == 0 ? dates[bar]
                    : bar + 1 < dates.size() ? dates[bar + 1] : from + 14;
                if (unit == Week) date = first_of(Week, date) - 7 * periods_back;
                else for (date -= periods_back; weekday(date) > 4;) date -= periods_back;
                want = local(date, market.opens);
            }
            const auto got = reader.reads[bar][i].open;
            if (got == want) continue;
            ok = false;
            std::cerr << "FAIL " << name << " time(\"" << timeframes[unit] << "\")";
            if (!plain) std::cerr << ", bars_back " << bars_back << ", timeframe_bars_back " << periods_back;
            std::cerr << " on chart bar " << bar + 1 << " of " << dates.size() << ": expected " << text(want)
                      << " UTC, got " << text(got) << '\n';
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool weekly : {false, true})
        for (const int stamp : {opens, 0})
            for (const Way way : {FromHistory, BesideRows, LiveOn}) ok &= check(weekly, stamp, way);
    for (const auto& market : markets) ok &= check_within_the_day(market);
    return ok ? 0 : 1;
}
