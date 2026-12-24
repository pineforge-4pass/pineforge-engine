#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can cut its days at the midnight of another place, and "each of its bars lasts from its stamp to the next one"
// (docs/pages/mtf.md). Beside 1500-0500,0830-1330 that can be 13:00, half an hour ahead of the close. The rows of an
// hour open at 8:30, 9:30 and so on, the last one at 12:30. So a day that is stamped at 13:00 has none of this session:
// it begins with the evening. "A week or a month without bars of its own is made of such days, each for the date of its
// first row" (the same page). The evening of a Friday is Monday's night. The file has a day of its own for it, stamped
// on the Friday, and another one for Monday's day part, stamped on the Sunday. Both are of the next week, and of the
// next month where that begins with the Monday. So a week ends with the Friday's last row and not with an evening of
// the next one, whose price it would show else, and it is over by then. It is so for the first days on file, too, and
// for several weeks and months, with a list of all trading days and without one, on a chart of an hour and on one of
// four hours that the run joins, for a request in the script's text and for one that the script makes while it runs.
// The dates and the prices are made up: the rows count from 1 on, and each trades at its number and a little below it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2033, month, day); }
constexpr Stamp first_monday = on(1, 3);
// The first date is a Monday and the first of August. September ends with a Friday, and with it a quarter.
constexpr Stamp first_date = on(8, 1), last_date = on(10, 14);

constexpr const char* zone = "Etc/GMT-8";
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 + minutes - 480) * minute; }
constexpr int evening = 900, cut = 780, day_part = 510, closes = 810;  // in minutes from midnight

struct Day {
    Bar bar;
    Stamp date;  // for which its first row trades
};
struct Data {
    std::vector<Bar> rows;
    std::vector<Day> days;
    SessionDates list;
};
Data data_of() {
    Data out;
    for (Stamp date = first_date; date <= last_date; ++date) {
        const Stamp weekday = (date - first_monday) % 7;
        if (weekday > 4) continue;
        const Stamp opens = at(date - (weekday ? 1 : 3), evening);
        out.list.emplace_back(opens, at(date, closes));
        const auto add = [&](Stamp stamp) {
            const auto number = static_cast<double>(out.rows.size() + 1);
            const Bar row{number, number, number - 0.25, number, 1, stamp};
            out.rows.push_back(row);
            // The last cut ahead of the row.
            const Stamp from = at((stamp + (480 - cut) * minute) / (1440 * minute), cut);
            if (out.days.empty() || out.days.back().bar.timestamp != from) {
                out.days.push_back({row, date});
                out.days.back().bar.timestamp = from;
                return;
            }
            Bar& day = out.days.back().bar;
            day.high = day.close = number;
            day.volume += 1;
        };
        for (int hour = 0; hour < 14; ++hour) add(opens + hour * 60 * minute);
        for (int from = day_part; from < closes; from += 60) add(at(date, from));
    }
    return out;
}

// Which week, two weeks of the year, month or quarter holds a date.
Stamp period(const std::string& timeframe, Stamp date) {
    const Stamp week = (date - first_monday) / 7, month = native_calendar::native_civil_date(date).month;
    if (timeframe == "W") return week;
    if (timeframe == "2W") return week / 2;
    return timeframe == "M" ? month : (month - 1) / 3;
}
// A requested bar: the numbers of its first and its last row, and its time.
struct Requested {
    int first, last;
    Stamp time;
};
std::vector<Requested> made_of_days(const Data& data, const std::string& timeframe) {
    std::vector<Requested> out;
    Stamp before = 0;
    for (const Day& day : data.days) {
        const auto its = period(timeframe, day.date);
        if (out.empty() || its != before) out.push_back({static_cast<int>(day.bar.open), 0, day.bar.timestamp});
        out.back().last = static_cast<int>(day.bar.close);
        before = its;
    }
    return out;
}

struct Request {
    const char* timeframe;
    bool ahead;  // with lookahead
};
constexpr Request asked[]{{"W", true}, {"W", false}, {"2W", true}, {"2W", false},
                          {"M", true}, {"M", false}, {"3M", true}, {"3M", false}};

struct Script final : source::PineStrategyHost {
    const bool during;  // whether the requests are made while the script runs
    std::vector<std::vector<Bar>> reads;
    std::vector<Bar> chart;

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Bar value{};

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) value = bar;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const char* hours, bool made) : during(made), now_(std::size(asked)) {
        set_syminfo_type("futures");
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < std::size(asked); ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || asked[place].ahead) now_[place] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; during && i < std::size(asked); ++i) {
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, asked[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asked[i].timeframe, asked[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
        chart.push_back(bar);
    }

    std::vector<Bar> now_;
};

bool check(const Data& data, const char* hours, bool listed, const char* timeframe, bool during) {
    const auto name = std::string(hours) + (listed ? ", all days listed" : "") + ", a chart of " + timeframe
        + " minutes" + (during ? ", made while it runs" : ", written in the script");
    Script script(hours, during);
    std::vector<Bar> file;
    for (const Day& day : data.days) file.push_back(day.bar);
    if ((!listed || script.set_symbol_calendar(data.list))
        && script.set_native_security_feed("D", file.data(), static_cast<int>(file.size())))
        script.run(data.rows.data(), static_cast<int>(data.rows.size()), "60", timeframe);
    if (!script.last_error().empty() || script.reads.size() < 3) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.reads.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    const auto text = [](int first, int last, Stamp time) {
        return "rows " + std::to_string(first) + '-' + std::to_string(last) + " from minute "
            + std::to_string((time - at(first_date, 0)) / minute);
    };
    const auto number = [](double price) { return static_cast<int>(price); };
    bool ok = true;
    for (std::size_t i = 0; i < std::size(asked); ++i) {
        const auto all = made_of_days(data, asked[i].timeframe);
        std::size_t wrong = 0;
        // Nothing tells whether the bar that the data end with goes on.
        for (std::size_t bar = 0; bar + 1 < script.reads.size(); ++bar) {
            const Bar& of_chart = script.chart[bar];
            const Requested* found = nullptr;
            for (const Requested& one : all)
                if (asked[i].ahead ? one.time <= of_chart.timestamp : one.last <= number(of_chart.close)) found = &one;
            const Bar& read = script.reads[bar][i];
            const auto want = found ? text(found->first, found->last, found->time) : "nothing";
            const auto got = read.timestamp ? text(number(read.open), number(read.close), read.timestamp) : "nothing";
            if (want == got || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << asked[i].timeframe << '"'
                      << (asked[i].ahead ? " with lookahead" : "") << " on the chart bar of "
                      << text(number(of_chart.open), number(of_chart.close), of_chart.timestamp) << ": expected "
                      << want << ", got " << got;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << script.reads.size() - 1 << " chart bars\n";
    }
    return ok;
}
}  // namespace

int main() {
    const auto data = data_of();
    bool ok = true;
    for (const char* const hours : {"1500-0500,0830-1330", "1500-0500,0830-1330:23456"})
        for (const bool listed : {false, true})
            for (const char* const timeframe : {"60", "240"})
                for (const bool during : {false, true}) ok &= check(data, hours, listed, timeframe, during);
    return ok ? 0 : 1;
}
