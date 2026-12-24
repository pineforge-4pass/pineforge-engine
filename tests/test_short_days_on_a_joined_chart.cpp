#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "Where a market opens on Sunday evening, a file with days from midnight to midnight has a short day for that Sunday:
// the first hours of Monday's session. In a week or a month it counts with that session, whichever place's midnight
// cuts the days" (docs/pages/mtf.md). A run can join its chart from such days, to weeks or to two days each, and its
// requests count the Sunday's day so there, too. A month that has a Sunday for its last date ends with the Friday, two
// weeks end with the Friday of the second one, and a week on a chart of two days ends with its Friday. That is so with
// a list of all trading days and without one, with the exchange's own days beside the run's and without them, for a
// request in the script's text and for one that the script makes while it runs, with lookahead and without it. On one
// of these Sundays the clocks go back. A market can have a night apart from its day. By the hours a Monday's opens on
// the Friday then, and the list of all trading days opens it on the Sunday.
//
// "But weeks or months on file that are cut at the same midnight end with that evening" (the same page). Beside such a
// file the Sunday's day stays the last one of its week or month, and none of them is over before it.
//
// The dates and the prices are made up: the hours count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Held = std::pair<int, int>;  // the numbers of the first and the last hour of a bar, zeros for nothing

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
constexpr Stamp in_2029(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
// A Monday and a Friday. September ends with a Sunday.
constexpr Stamp first = in_2029(8, 6), last = in_2029(11, 16);
constexpr Stamp clocks_back = in_2029(11, 4);

// So many hours behind midnight on this date, by the exchange's clock.
Stamp by_clock(Stamp date, int hours) {
    const bool summer = date < clocks_back || (date == clocks_back && hours < 2);
    return (date * 24 + hours + (summer ? 4 : 5)) * hour;
}

enum class Beside { nothing, days, weeks_and_months };

struct Market {
    const char* hours;
    int opens;  // on the evening before the date of the session
    int closes = 17;
    int pause = 0;  // the hour between a night and the day, if there is one
};
constexpr Market markets[]{{"1700-1700", 17}, {"1800-1700:23456", 18}};
constexpr Market night_apart{"1900-0700,0800-1300:23456", 19, 13, 7};

struct Scene {
    Market market;
    bool by_exchange;  // whether the exchange's midnights cut the days, or else those of UTC
    const char* chart;
    std::vector<std::string> asked;
    Beside beside;
    bool listed;

    Stamp midnight(Stamp date) const { return by_exchange ? by_clock(date, 0) : date * whole_day; }
    std::string name(bool during) const {
        return std::string(market.hours) + ", days cut at midnight " + (by_exchange ? "of the exchange" : "UTC")
            + ", a " + chart + " chart, "
            + (beside == Beside::days ? "these days beside it, "
               : beside == Beside::weeks_and_months ? "weeks and months that are cut there beside it, " : "")
            + (listed ? "all days listed, " : "") + (during ? "made while it runs" : "written in the script");
    }
};

struct Day {
    Bar bar;
    Stamp date;     // by the midnights
    Stamp session;  // the trading date of its first hour
};
struct Data {
    std::vector<Day> days;
    SessionDates list;
};
Data data_of(const Scene& scene) {
    Data out;
    int number = 0;
    for (Stamp date = first; date <= last; ++date) {
        if ((date - first) % 7 > 4) continue;
        const Market& market = scene.market;
        const Stamp opens = by_clock(date - 1, market.opens), closes = by_clock(date, market.closes);
        out.list.emplace_back(opens, closes);
        for (Stamp at = opens; at < closes; at += hour) {
            if (market.pause && at == by_clock(date, market.pause)) continue;
            const Stamp its = at < scene.midnight(date) ? date - 1 : at < scene.midnight(date + 1) ? date : date + 1;
            const auto price = static_cast<double>(++number);
            if (out.days.empty() || out.days.back().date != its) {
                out.days.push_back({{price, price, price, price, 1, scene.midnight(its)}, its, date});
                continue;
            }
            Bar& bar = out.days.back().bar;
            bar.high = bar.close = price;
            bar.volume += 1;
        }
    }
    return out;
}

// The week, the two weeks of the year or the month of a date. The year begins with a Monday.
Stamp period(const std::string& timeframe, Stamp date) {
    if (timeframe == "M") return native_calendar::native_civil_date(date).month;
    return (date - in_2029(1, 1)) / (timeframe == "W" ? 7 : 14);
}
// The bars that these days make by their trading dates. With `cut` they are those of a file that is cut at the same
// midnights, each stamped at the first one of its week or month.
std::vector<Bar> made_of_days(const Data& data, const Scene& scene, const std::string& timeframe, bool cut) {
    std::vector<Bar> bars;
    Stamp before = 0;
    for (const Day& day : data.days) {
        const Stamp its = period(timeframe, cut ? day.date : day.session);
        if (!bars.empty() && its == before) {
            bars.back().high = bars.back().close = day.bar.close;
            bars.back().volume += day.bar.volume;
            continue;
        }
        before = its;
        bars.push_back(day.bar);
        auto begins = day.date;
        while (cut && period(timeframe, begins - 1) == its) --begins;
        bars.back().timestamp = scene.midnight(begins);
    }
    return bars;
}

Held held(const Bar& bar) { return {static_cast<int>(bar.open), static_cast<int>(bar.close)}; }

struct Request {
    std::string timeframe;
    bool ahead;  // with lookahead
};

struct Script final : source::PineStrategyHost {
    const std::vector<Request>& asked;
    const bool during;  // whether the requests are made while the script runs
    std::vector<std::vector<Held>> reads;
    std::vector<Held> rows;  // the hours of each chart bar

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Held value{};

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) value = held(bar);
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const Market& market, const std::vector<Request>& requests, bool made)
        : asked(requests), during(made), now_(requests.size()) {
        set_syminfo_type(market.pause ? "futures" : "forex");
        set_syminfo_timezone("America/New_York");
        set_syminfo_session(market.hours);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < asked.size(); ++i)
            register_security_eval(static_cast<int>(i), asked[i].timeframe, input_tf_, asked[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || asked[place].ahead) now_[place] = held(bar);
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; during && i < asked.size(); ++i) {
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, asked[i].timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(
                    make_runtime_security_cursor(asked[i].timeframe, asked[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
        rows.push_back(held(bar));
    }

    std::vector<Held> now_;
};

bool check(const Scene& scene, bool during) {
    const Data data = data_of(scene);
    const bool cut = scene.beside == Beside::weeks_and_months;
    std::vector<Request> asked;
    for (const auto& timeframe : scene.asked)
        for (const bool ahead : {false, true}) asked.push_back({timeframe, ahead});
    std::vector<Bar> days;
    for (const Day& day : data.days) days.push_back(day.bar);
    Script script(scene.market, asked, during);
    const auto beside = [&](const std::string& timeframe, const std::vector<Bar>& bars) {
        return script.set_native_security_feed(timeframe, bars.data(), static_cast<int>(bars.size()));
    };
    bool ready = !scene.listed || script.set_symbol_calendar(data.list);
    if (scene.beside == Beside::days) ready = beside("D", days) && ready;
    if (cut)
        for (const char* const timeframe : {"W", "M"})
            ready = beside(timeframe, made_of_days(data, scene, timeframe, true)) && ready;
    if (ready) script.run(days.data(), static_cast<int>(days.size()), "1D", scene.chart);
    const auto name = scene.name(during);
    if (!ready || !script.last_error().empty() || script.reads.size() < 10) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.reads.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    const auto text = [](const Held& of) { return std::to_string(of.first) + " to " + std::to_string(of.second); };
    bool ok = true;
    for (std::size_t i = 0; i < asked.size(); ++i) {
        const auto bars = made_of_days(data, scene, asked[i].timeframe, cut);
        std::size_t wrong = 0;
        for (std::size_t at = 0; at < script.reads.size(); ++at) {
            // With lookahead a chart bar shows the bar that holds its first hour, else the last one that is over by its
            // end.
            const Held& chart = script.rows[at];
            const auto shows = [&](const Bar& bar) {
                return asked[i].ahead ? held(bar).first <= chart.first : held(bar).second <= chart.second;
            };
            std::size_t found = 0;
            while (found + 1 < bars.size() && shows(bars[found + 1])) ++found;
            // The first bar can lack what lies ahead of the data, and nothing tells whether the last one goes on.
            if (!found || found + 1 == bars.size()) continue;
            const Held want = held(bars[found]), &got = script.reads[at][i];
            if (got == want || wrong++) continue;
            std::cerr << "FAIL [" << name << "] \"" << asked[i].timeframe << "\" "
                      << (asked[i].ahead ? "with" : "without") << " lookahead, on the chart bar of the hours "
                      << text(chart) << ": expected " << text(want) << ", got " << text(got);
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << script.reads.size() << " chart bars\n";
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    const auto play = [&](const Scene& scene) {
        for (const bool during : {false, true}) ok &= check(scene, during);
    };
    for (const Market& market : markets) {
        for (const bool by_exchange : {false, true})
            for (const Beside beside : {Beside::nothing, Beside::days}) {
                for (const bool listed : {false, true})
                    play({market, by_exchange, "1W", {"2W", "M"}, beside, listed});
                play({market, by_exchange, "2D", {"W"}, beside, false});
            }
        play({market, false, "1W", {"M"}, Beside::weeks_and_months, false});
        play({market, false, "2D", {"W"}, Beside::weeks_and_months, false});
    }
    for (const Beside beside : {Beside::nothing, Beside::days})
        play({night_apart, true, "1W", {"2W", "M"}, beside, true});
    return ok ? 0 : 1;
}
