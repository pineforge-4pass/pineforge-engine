#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md), and
// where the exchange has a bar of its own for that week or month it sees the prices of this bar. Such a bar can open
// later than the hours open its week or month. Here a Monday opens on Saturday by the hours, and its weekend didn't
// trade: on file its week and its month open on Monday. Another Monday is told to open with a Friday off, three hours
// behind the usual opening of a Friday. And a day off can trade in its evening alone, of which nobody has told the run.
// This evening "is a trading date of its own" (docs/pages/timeframes.md), and on file a week and a month open with it.
// Each of these weeks and months has the prices and the time of its own bar on file. Those of the bar in front are over
// by then.
//
// It is the same with the exchange's days beside these files and without them, on a chart of hours and on one of days
// that the run joins from hours, for a request in the script's text and for one that the script makes while it runs.
// The hours, the dates and the prices are made up. No two hours have the same price.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour_ms = 3'600'000;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr const char* zone = "Asia/Dubai";
constexpr Stamp ahead_of_utc = 4;  // in hours, all year

struct Hour {
    Stamp opens, date;  // the date for which it trades
    double price;
};

// The hours of a day from one time up to another one, as trading of a date.
void trade(std::vector<Hour>& hours, Stamp day, int from, int until, Stamp date) {
    for (int clock = from; clock < until; ++clock) {
        const int k = static_cast<int>(hours.size());
        hours.push_back({(day * 24 + clock - ahead_of_utc) * hour_ms, date, 1000 + k * (k + 383) % 997 + k / 1e4});
    }
}

constexpr Stamp friday_off = on(2030, 3, 1), without_weekend = on(2030, 7, 1);  // a Friday and a Monday

// Every weekday trades from 7:00 to 22:00, and a Monday from 10:00 to 18:00 on its Saturday and its Sunday, too. The
// Monday behind the Friday off also has these hours on that Friday, or a weekend ahead of a Monday doesn't trade.
std::vector<Hour> with_weekends(bool with_friday) {
    std::vector<Hour> hours;
    for (Stamp date = on(2030, 2, 4); date <= on(2030, 8, 30); ++date) {
        if (weekday(date) > 4 || (with_friday && date == friday_off)) continue;
        if (with_friday && date == friday_off + 3) trade(hours, friday_off, 10, 18, date);
        const bool weekend = weekday(date) == 0 && (with_friday || date != without_weekend);
        for (const int ahead : {2, 1})
            if (weekend) trade(hours, date - ahead, 10, 18, date);
        trade(hours, date, 7, 22, date);
    }
    return hours;
}

// Every weekday trades from 9:00 to 15:00, but a Monday and a Friday do from 18:00 to 19:00 alone.
std::vector<Hour> with_evenings() {
    std::vector<Hour> hours;
    for (Stamp date = on(2030, 9, 2); date <= on(2030, 12, 20); ++date) {
        if (weekday(date) > 4) continue;
        const bool evening = date == on(2030, 10, 7) || date == on(2030, 11, 1);
        trade(hours, date, evening ? 18 : 9, evening ? 19 : 15, date);
    }
    return hours;
}

// Their hours change on a date, ahead of the data.
constexpr const char* weekends = "0900-1700:23456#20300107/0700-2200:3456|1000F2-1800F2,1000F1-1800F1,0700-2200:2";

struct Scene {
    const char *name, *session;
    std::vector<Hour> hours;
    bool told;  // of the Friday off and of the hours of the Monday behind it
};

int yyyymmdd(Stamp date) {
    const auto civil = native_calendar::native_civil_date(date);
    return static_cast<int>(civil.year * 10000 + civil.month * 100 + civil.day);
}
std::string text(Stamp ms) {
    const auto hour = ms / hour_ms + ahead_of_utc;
    return std::to_string(yyyymmdd(hour / 24)) + ' ' + std::to_string(hour % 24) + ":00";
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

struct Seen {
    double close = std::nan("");
    Stamp time = 0;
};

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Seen seen;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete) seen = {bar.close, bar.timestamp};
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

constexpr std::array<const char*, 2> asked{"W", "M"};

struct Look {
    Stamp opens;  // the chart bar
    std::array<Seen, asked.size()> seen;
};

// Asks for both in its text, or `during` its run.
struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;

    Script(const char* session, bool during) : during_(during) {
        set_syminfo_type("futures");
        set_syminfo_timezone(zone);
        set_syminfo_session(session);
        if (during) runtime_contexts().enable_history();
    }

private:
    const bool during_;
    std::array<Seen, asked.size()> now_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during_ && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) now_[static_cast<std::size_t>(id)] = {bar.close, bar.timestamp};
    }
    Seen made(std::uint64_t i) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({i, asked[i], service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked[i], false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).seen;
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; during_ && i < asked.size(); ++i) now_[i] = made(i);
        looks.push_back({bar.timestamp, now_});
    }
};

bool check(const Scene& scene, const char* chart, bool days, bool during) {
    const std::string name = std::string("[") + scene.name + "; a chart of " + chart
        + (days ? ", beside days, weeks and months" : ", beside weeks and months")
        + (during ? ", asked while it runs] " : ", asked in the text] ");
    const auto& hours = scene.hours;
    std::vector<Bar> rows;
    for (const Hour& hour : hours) rows.push_back({hour.price, hour.price, hour.price, hour.price, 1, hour.opens});
    const File daily = file_of(hours, 'D');
    std::vector<File> files;
    Script script(scene.session, during);
    const auto give = [&](const char* timeframe, const std::vector<Bar>& bars) {
        return script.set_native_security_feed(timeframe, bars.data(), static_cast<int>(bars.size()));
    };
    bool taken = !days || give("D", daily.bars);
    for (const char* const timeframe : asked) {
        files.push_back(file_of(hours, *timeframe));
        taken = give(timeframe, files.back().bars) && taken;
    }
    if (scene.told)
        taken = script.add_session_holiday(yyyymmdd(friday_off))
            && script.add_session_correction(yyyymmdd(friday_off + 3),
                                             "1000F3-1800F3,1000F2-1800F2,1000F1-1800F1,0700-2200") && taken;
    if (taken) script.run(rows.data(), static_cast<int>(rows.size()), "60", chart);
    const auto& looks = script.looks;
    if (script.last_run_status() || !script.last_error().empty() || looks.size() < daily.bars.size()) {
        std::cerr << "NOT PLAYED " << name << looks.size() << " chart bars and '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        const auto& bars = files[i].bars;
        const auto& ends = files[i].last;
        // The bars on file count from 1 on. 0 is none.
        const auto bar_up_to = [&](std::size_t number) {
            return number ? "the bar whose last hour is " + text(hours[ends[number - 1]].opens) : std::string("no bar");
        };
        int early = 0, late = 0, misdated = 0;
        std::string found;
        // Nothing tells whether the last chart bar goes on behind the data.
        for (std::size_t at = 0; at + 1 < looks.size(); ++at) {
            const auto next = std::lower_bound(hours.begin(), hours.end(), looks[at + 1].opens,
                                               [](const Hour& hour, Stamp ms) { return hour.opens < ms; });
            const auto end = static_cast<std::size_t>(next - hours.begin());
            const auto want = static_cast<std::size_t>(std::lower_bound(ends.begin(), ends.end(), end) - ends.begin());
            const Seen& seen = looks[at].seen[i];
            const auto its = std::find_if(bars.begin(), bars.end(),
                                          [&](const Bar& bar) { return bar.close == seen.close; });
            const auto got = its == bars.end() ? std::size_t{0} : static_cast<std::size_t>(its - bars.begin()) + 1;
            // The first bar has begun ahead of the data, and the hours tell its opening.
            const bool dated = got < 2 || seen.time == its->timestamp;
            if (got == want && dated) continue;
            early += got > want;
            late += got < want;
            misdated += got == want;
            if (found.empty())
                found = "the chart bar from " + text(looks[at].opens) + " on shows " + bar_up_to(got)
                    + " with the time " + text(seen.time) + ", not " + bar_up_to(want);
        }
        if (found.empty()) continue;
        ok = false;
        std::cerr << "FAIL " << name << '"' << asked[i] << "\": " << early << " chart bars show a later bar, " << late
                  << " an earlier one, " << misdated << " another time; first " << found << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    const std::vector<Scene> scenes{
        {"a Monday opens on Saturday, and its weekend didn't trade", weekends, with_weekends(false), false},
        {"a Monday is told to open with a Friday off", weekends, with_weekends(true), true},
        {"days off trade in their evenings alone", "0900-1500", with_evenings(), false},
    };
    bool ok = true;
    for (const Scene& scene : scenes)
        for (const char* const chart : {"60", "1D"})
            for (const bool days : {false, true})
                for (const bool during : {false, true}) ok &= check(scene, chart, days, during);
    return ok ? 0 : 1;
}
