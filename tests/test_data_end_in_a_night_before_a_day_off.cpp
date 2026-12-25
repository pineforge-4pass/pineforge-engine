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

// Hours such as 1500-0500,0900-1300 put a night in front of each date, and "a market can trade the night in front of a
// day off. Then it counts for the next day that trades, and this day opens there" (docs/pages/timeframes.md, recorded
// on TradingView: test_request_day_of_two_bars.cpp). The data can end with such a night, so that no row by day shows
// for which date it counts. By the hours it is the date that was off, of which nobody has told the run. But the
// exchange's own file of days goes on without a bar for that date, and its next bar holds the night. So the day in
// front of the night is over with its own close, and the month that ends with it is, too: "with lookahead off, a chart
// bar sees the last period that has ended by" its own end (docs/pages/mtf.md). A month that ends a day earlier would
// lack that day's price, and one that shows it a day earlier would show a price that is still to come. With lookahead
// the night has the bar that holds it, its day, its week and its month. The file can stamp its days at the exchange's
// midnight, at that of another place, which lies in the day's own session here, or at their closes, and it can come
// alone or with the exchange's weeks and months. Its last day can open at a price that no row has, as after an auction.
// Each way gives the same answers, on a chart of an hour and on one of four hours that the run joins, for a request in
// the script's text and for one that the script makes while it runs. The dates and the prices are made up: the rows of
// an hour count from 1 on, and each trades at its number and a little below it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2033, month, day); }
constexpr Stamp first_monday = on(1, 3);

// The hours count from the midnight of the date for which they trade.
struct Market {
    const char *hours, *zone;
    int behind_utc, opens, night_ends, day_opens, closes;
    bool on_fridays;  // whether the night of a Monday lies on Friday's evening, or else on Sunday's
};
constexpr Market markets[]{{"1500-0500,0900-1300", "Etc/GMT-8", -8, -9, 5, 9, 13, true},
                           {"1900-0700,0900-1300", "Etc/GMT+6", 6, -5, 7, 9, 13, false}};

// The rows end with the night in front of `off`. It is a weekday and begins a month.
struct Scene {
    const char* name;
    Stamp from, off, next;
};
constexpr Scene scenes[]{{"a Friday off", on(1, 31), on(4, 1), on(4, 4)},
                         {"a Monday off", on(5, 30), on(8, 1), on(8, 2)}};

enum class Stamps { midnight, midnight_elsewhere, close };
struct Files {
    const char* name;
    Stamps stamps;
    bool own_price = false;  // whether the last day opens at a price that no row has
};
constexpr Files files[]{{"midnight", Stamps::midnight},
                        {"midnight, the last one with an opening price of its own", Stamps::midnight, true},
                        {"the midnight of another place", Stamps::midnight_elsewhere},
                        {"their closes", Stamps::close}};

struct Day {
    Bar bar;
    Stamp date, opens;
};
struct Data {
    std::vector<Bar> rows;
    std::vector<Day> days;
};
Data data_of(const Market& market, const Scene& scene) {
    Data out;
    for (Stamp date = scene.from; date <= scene.next; ++date) {
        if ((date - first_monday) % 7 > 4 || date == scene.off) continue;
        // The night lies on the evening before the first of the dates that didn't trade.
        const Stamp behind = date == scene.next ? scene.off : date;
        const bool monday = (behind - first_monday) % 7 == 0;
        const Stamp evening = (behind - (monday && market.on_fridays ? 3 : 1)) * 24 + 24 + market.behind_utc;
        const Stamp midnight = date * 24 + market.behind_utc;
        const auto add = [&](Stamp at) {
            const auto number = static_cast<double>(out.rows.size() + 1);
            const Bar row{number, number, number - 0.25, number, 1, at * hour};
            out.rows.push_back(row);
            if (out.days.empty() || out.days.back().date != date) {
                out.days.push_back({row, date, row.timestamp});
                return;
            }
            Bar& day = out.days.back().bar;
            day.high = day.close = number;
            day.volume += 1;
        };
        for (int at = market.opens; at < market.night_ends; ++at) add(evening + at);
        for (int at = market.day_opens; date != scene.next && at < market.closes; ++at) add(midnight + at);
    }
    return out;
}

// Which day, week, month or quarter holds a date.
Stamp period(const std::string& timeframe, Stamp date) {
    const Stamp month = native_calendar::native_civil_date(date).month;
    if (timeframe == "D") return date;
    if (timeframe == "W") return (date - first_monday) / 7;
    return timeframe == "M" ? month : (month - 1) / 3;
}
// The exchange's bars of a timeframe with the stamps that its file gives them.
std::vector<Bar> file_of(const Data& data, const Market& market, const Scene& scene, const std::string& timeframe,
                         const Files& file) {
    std::vector<Bar> bars;
    Stamp before = 0;
    for (const Day& day : data.days) {
        const auto its = period(timeframe, day.date);
        if (bars.empty() || its != before) {
            bars.push_back(day.bar);
            if (file.own_price && day.date == scene.next) bars.back().open += 0.25;
            const bool closes = file.stamps == Stamps::close;
            Stamp named = day.date;
            // The last day of the week or of the month that trades. It can be still to come.
            while (closes && period(timeframe, named + 1) == its) ++named;
            while (closes && ((named - first_monday) % 7 > 4 || named == scene.off)) --named;
            const int at = file.stamps == Stamps::midnight ? 0 : closes ? market.closes : market.closes - 1;
            bars.back().timestamp = (named * 24 + market.behind_utc + at) * hour;
        }
        Bar& bar = bars.back();
        bar.high = bar.close = day.bar.close;
        if (its == before) bar.volume += day.bar.volume;
        before = its;
    }
    return bars;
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
        if (out.empty() || its != before) out.push_back({static_cast<int>(day.bar.open), 0, day.opens});
        out.back().last = static_cast<int>(day.bar.close);
        before = its;
    }
    return out;
}

struct Request {
    const char* timeframe;
    bool ahead;  // with lookahead
};
constexpr Request asked[]{{"D", true}, {"D", false}, {"W", true},  {"W", false},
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

    Script(const Market& market, bool made) : during(made), now_(std::size(asked)) {
        set_syminfo_type("futures");
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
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

bool check(const Data& data, const Market& market, const Scene& scene, const Files& file, bool days_alone,
           const char* timeframe, bool during) {
    const auto name = std::string(market.hours) + ", " + scene.name
        + (days_alone ? ", days stamped at " : ", days, weeks and months stamped at ") + file.name + ", a chart of "
        + timeframe + " minutes" + (during ? ", made while it runs" : ", written in the script");
    Script script(market, during);
    bool given = true;
    for (const char* const unit : {"D", "W", "M"}) {
        if (days_alone && *unit != 'D') break;
        const auto bars = file_of(data, market, scene, unit, file);
        given = given && script.set_native_security_feed(unit, bars.data(), static_cast<int>(bars.size()));
    }
    if (given) script.run(data.rows.data(), static_cast<int>(data.rows.size()), "60", timeframe);
    if (!script.last_error().empty() || script.reads.size() < 3) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.reads.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    const auto text = [&](int first, int last, Stamp time) {
        return "rows " + std::to_string(first) + '-' + std::to_string(last) + " from hour "
            + std::to_string((time - data.rows.front().timestamp) / hour);
    };
    const auto number = [](double price) { return static_cast<int>(price); };
    bool ok = true;
    for (std::size_t i = 0; i < std::size(asked); ++i) {
        const auto all = made_of_days(data, asked[i].timeframe);
        std::size_t wrong = 0;
        // Nothing tells whether the bar that the data end with goes on.
        for (std::size_t at = 0; at + 1 < script.reads.size(); ++at) {
            const Bar& of_chart = script.chart[at];
            const Requested* found = nullptr;
            for (const Requested& bar : all)
                if (asked[i].ahead ? bar.time <= of_chart.timestamp : bar.last <= number(of_chart.close)) found = &bar;
            if (!found || found == &all.front()) continue;  // the data can begin inside the first one
            const Bar& read = script.reads[at][i];
            const auto want = text(found->first, found->last, found->time);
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
    bool ok = true;
    for (const Market& market : markets)
        for (const Scene& scene : scenes) {
            const auto data = data_of(market, scene);
            for (const Files& file : files)
                for (const bool days_alone : {true, false})
                    for (const char* const timeframe : {"60", "240"})
                        for (const bool during : {false, true})
                            ok &= check(data, market, scene, file, days_alone, timeframe, during);
        }
    return ok ? 0 : 1;
}
