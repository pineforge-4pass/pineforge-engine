#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// No two of the exchange's own weekly or monthly bars "share a week or a month" (docs/pages/timeframes.md). In a market
// that opens each date on the evening before, the evening ahead of days off belongs to the next date that trades. Here
// the last date of December and the first two of January are off, so January's bar opens on the evening of 30 December.
// By the hours that evening is of 31 December, and to a run that was told no day off December seems to have two bars on
// file. The later one is January's all the same. "With lookahead off, a chart bar sees the last period that has ended
// by the chart bar's end" (docs/pages/mtf.md). So none sees January's last price ahead of January's last trade. A
// Friday is off as well, and so it is with the next week, which opens on Thursday's evening. Behind another Friday off
// a whole week is off, too, and the last bar on file is of the week behind that one. "With lookahead on, it sees the
// period that holds the chart bar's start" (the same page).
//
// It is the same with the exchange's days beside these files and without them, on a chart of hours and on one of days
// that the run joins from hours, for a request in the script's text and for one that the script makes while it runs. A
// run that was told of the days off shows it, too. One thing is left open here for a run without that word: by the
// hours the bar in front goes on over the evening, so it can come later than it should, with the end of the next date
// at the latest.
//
// The hours, the dates and the prices are made up. No two hours have the same price.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour_ms = 3'600'000;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0

// From Tuesday to Friday a date is one piece from the evening before on. Monday has Friday's evening.
constexpr const char *market_hours = "1800-1700:3456|1800F3-2300F3,0800-1700:2", *zone = "Asia/Dubai";
constexpr Stamp ahead_of_utc = 4;  // in hours, all year

constexpr Stamp first = on(2030, 11, 4), last = on(2031, 3, 28);  // a Monday and a Friday
constexpr Stamp days_off[]{on(2030, 12, 31), on(2031, 1, 1),  on(2031, 1, 2),  on(2031, 2, 14), on(2031, 3, 14),
                           on(2031, 3, 17),  on(2031, 3, 18), on(2031, 3, 19), on(2031, 3, 20), on(2031, 3, 21)};
bool off(Stamp date) { return std::find(std::begin(days_off), std::end(days_off), date) != std::end(days_off); }

struct Hour {
    Stamp opens, date;  // the date for which it trades
    double price;
};

// Each date trades from 18:00 to 23:00 on the evening of the one before, and from 8:00 to 17:00 on its own day.
std::vector<Hour> trade() {
    std::vector<Hour> hours;
    const auto add = [&](Stamp day, int from, int until, Stamp date) {
        for (int clock = from; clock < until; ++clock) {
            const int k = static_cast<int>(hours.size());
            hours.push_back({(day * 24 + clock - ahead_of_utc) * hour_ms, date,
                             1000 + k * (k + 383) % 997 + k / 1e4});
        }
    };
    Stamp before = first - 3;
    for (Stamp date = first; date <= last; ++date) {
        if (weekday(date) > 4 || off(date)) continue;
        add(before, 18, 23, date);
        add(date, 8, 17, date);
        before = date;
    }
    return hours;
}

int yyyymmdd(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
}
Stamp local_date(const Hour& hour) { return (hour.opens / hour_ms + ahead_of_utc) / 24; }
std::string text(const Hour& hour) {
    return std::to_string(yyyymmdd(local_date(hour))) + ' '
        + std::to_string((hour.opens / hour_ms + ahead_of_utc) % 24) + ":00";
}

struct File {
    std::vector<Bar> bars;
    std::vector<std::size_t> last;  // by bar, its last hour
};

// The exchange's days, weeks or months. Each has the stamp of its first hour.
File file_of(const std::vector<Hour>& hours, char unit) {
    File file;
    Stamp period = 0;
    for (std::size_t k = 0; k < hours.size(); ++k) {
        const Stamp date = hours[k].date;
        const Stamp its = unit == 'W' ? date - weekday(date) : unit == 'M' ? yyyymmdd(date) / 100 : date;
        const double price = hours[k].price;
        if (file.bars.empty() || its != period) {
            file.bars.push_back({price, price, price, price, 0, hours[k].opens});
            file.last.push_back(k);
        }
        period = its;
        Bar& bar = file.bars.back();
        bar.high = std::max(bar.high, price);
        bar.low = std::min(bar.low, price);
        bar.close = price;
        bar.volume += 1;
        file.last.back() = k;
    }
    return file;
}

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double close = std::nan("");

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) close = bar.close;
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

constexpr std::array<const char*, 2> asked{"W", "M"};
using Closes = std::array<double, asked.size()>;

struct Look {
    Stamp opens;  // the chart bar
    Closes closes;
};

// Asks for both in its text, or `during` its run. `ahead`: with lookahead.
struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;

    Script(bool during, bool ahead) : during_(during), ahead_(ahead) {
        now_.fill(std::nan(""));
        set_syminfo_type("futures");
        set_syminfo_timezone(zone);
        set_syminfo_session(market_hours);
        if (during) runtime_contexts().enable_history();
    }

private:
    const bool during_, ahead_;
    Closes now_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during_ && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i], input_tf_, ahead_, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || ahead_) now_[static_cast<std::size_t>(id)] = bar.close;
    }
    double made(std::uint64_t i) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({i, asked[i], service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked[i], ahead_, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).close;
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; during_ && i < asked.size(); ++i) now_[i] = made(i);
        looks.push_back({bar.timestamp, now_});
    }
};

struct Run {
    const char* chart;  // its timeframe
    bool told;          // of the days off
    bool days;          // whether the exchange's days are on file, too
    bool ahead, during;
};

bool check(const std::vector<Hour>& hours, const Run& run) {
    const std::string name = std::string("[a chart of ") + run.chart
        + (run.told ? ", told of the days off" : ", told no day off")
        + (run.days ? ", beside days, weeks and months" : ", beside weeks and months")
        + (run.ahead ? ", with lookahead" : "") + (run.during ? ", asked while it runs] " : ", asked in the text] ");

    std::vector<Bar> rows;
    for (const Hour& hour : hours) rows.push_back({hour.price, hour.price, hour.price, hour.price, 1, hour.opens});
    const File days = file_of(hours, 'D');
    std::vector<File> files;
    Script script(run.during, run.ahead);
    const auto give = [&](const char* timeframe, const std::vector<Bar>& bars) {
        return script.set_native_security_feed(timeframe, bars.data(), static_cast<int>(bars.size()));
    };
    bool taken = !run.days || give("D", days.bars);
    for (const char* const timeframe : asked) {
        files.push_back(file_of(hours, *timeframe));
        taken = give(timeframe, files.back().bars) && taken;
    }
    for (const Stamp date : days_off) taken = (!run.told || script.add_session_holiday(yyyymmdd(date))) && taken;
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", run.chart);
    const auto& looks = script.looks;
    if (script.last_run_status() || !script.last_error().empty() || looks.size() < days.bars.size()) {
        std::cerr << "NOT PLAYED " << name << looks.size() << " chart bars and '" << script.last_error() << "'\n";
        return false;
    }

    const auto hour_from = [&](Stamp ms) {
        const auto its = std::lower_bound(hours.begin(), hours.end(), ms,
                                          [](const Hour& hour, Stamp at) { return hour.opens < at; });
        return static_cast<std::size_t>(its - hours.begin());
    };
    bool ok = true;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        const auto& bars = files[i].bars;
        const auto& ends = files[i].last;
        // The bars on file count from 1 on. 0 is none.
        const auto shown = [&](double close) {
            const auto its = std::find_if(bars.begin(), bars.end(), [&](const Bar& bar) { return bar.close == close; });
            return its == bars.end() ? std::size_t{0} : static_cast<std::size_t>(its - bars.begin()) + 1;
        };
        const auto over_by = [&](std::size_t hour) {  // how many of them end ahead of this hour
            return static_cast<std::size_t>(std::lower_bound(ends.begin(), ends.end(), hour) - ends.begin());
        };
        const auto bar_up_to = [&](std::size_t number) {
            return number ? "the bar whose last hour is " + text(hours[ends[number - 1]]) : std::string("no bar");
        };
        int early = 0, late = 0;
        std::string found;
        // Nothing tells whether the last chart bar goes on behind the data.
        for (std::size_t at = 0; at + 1 < looks.size(); ++at) {
            const auto begin = hour_from(looks[at].opens), end = hour_from(looks[at + 1].opens);
            if (begin == end || end == hours.size()) {
                std::cerr << "FAIL " << name << "a chart bar without an hour\n";
                return false;
            }
            const auto want = run.ahead ? over_by(begin) + 1 : over_by(end);
            const auto got = shown(looks[at].closes[i]);
            if (got == want) continue;
            // The bar in front of such an evening, up to the end of the date that this evening opens.
            if (!run.told && !run.ahead && want > 0 && got + 1 == want) {
                const Hour& next = hours[ends[want - 1] + 1];
                if (off(local_date(next) + 1) && hours[end].date <= next.date) continue;
            }
            early += got > want;
            late += got < want;
            if (found.empty())
                found = "the chart bar up to the hour " + text(hours[end - 1]) + " shows " + bar_up_to(got)
                    + ", not " + bar_up_to(want);
        }
        if (found.empty()) continue;
        ok = false;
        std::cerr << "FAIL " << name << '"' << asked[i] << "\": " << early << " chart bars show a later bar, " << late
                  << " an earlier one; first " << found << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    const auto hours = trade();
    bool ok = true;
    for (const char* const chart : {"60", "1D"})
        for (const bool told : {false, true})
            for (const bool days : {false, true})
                for (const bool ahead : {false, true})
                    for (const bool during : {false, true}) ok &= check(hours, {chart, told, days, ahead, during});
    return ok ? 0 : 1;
}
