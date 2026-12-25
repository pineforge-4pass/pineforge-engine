#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can stamp the exchange's weeks and months where each of them ends. "With either stamp the week or the month
// opens by the usual hours, unless the run's bars show another first day, such as the night in front of a day off that
// nobody told" (docs/pages/mtf.md). In hours over midnight that night opens the day behind the day off: Monday's bar
// opens on Thursday's evening where the Friday is off. So the week before is over with Thursday's chart bar, as the
// stamp of its bar on file says, and Monday's is the first one of the next week. The same holds for a month that begins
// or ends with a day off, on a chart of days and on one of weeks, whether the run is told of the days off or not. The
// chart's own days can be stamped at their closes, too. Thursday's bar has the stamp of the week that it ends then, and
// it is still that week's last one.
//
// Without lookahead a request shows the last week or month that is over with the chart bar, and with it the one that
// holds the chart bar's first day. The dates and the prices are made up: the days open at 1, 2, 3 and so on, and each
// closes half a point higher.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2031, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0
constexpr Stamp file_begins = on(1, 6), chart_begins = on(3, 3), last_date = on(5, 30);
constexpr std::array<Stamp, 3> days_off{on(3, 14), on(3, 31), on(5, 1)};  // a Friday, a Monday and a Thursday

bool trades(Stamp date) {
    return weekday(date) < 5 && std::find(days_off.begin(), days_off.end(), date) == days_off.end();
}

struct Market {
    const char *hours, *zone;
    int ahead_of_utc, evening, closes;  // in minutes; a day opens on an evening before its date
    // Behind a day off that is the evening of the last date that traded. Or the exchange joins the short session of the
    // day off with the next date, and it is the evening before the day off.
    bool joined;
};
constexpr Market markets[]{{"1500-0500,0845-1345", "Etc/GMT-8", 480, 900, 825, false},
                           {"1700-0100,0900-1500:23456", "UTC", 0, 1020, 900, false},
                           {"1700-1600", "Etc/GMT+6", -360, 1020, 960, true}};

struct Chart {
    const char *timeframe, *asked;
};
constexpr Chart charts[]{{"1D", "1W"}, {"1D", "1M"}, {"1W", "1M"}};

// The first date of the day, the week or the month that holds this one.
Stamp period(const std::string& timeframe, Stamp date) {
    if (timeframe == "1W") return date - weekday(date);
    return timeframe == "1M" ? date - native_calendar::native_civil_date(date).day + 1 : date;
}

using Looks = std::array<double, 4>;  // without lookahead and with it, in the text and then made while the script runs

struct Script final : source::PineStrategyHost {
    std::vector<Looks> looks;  // by chart bar

    Script(const Market& market, std::string timeframe) : asked_(std::move(timeframe)) {
        set_syminfo_timezone(market.zone);
        set_syminfo_session(market.hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double close = 0;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) close = bar.close;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    double made(bool ahead) {
        auto& service = runtime_contexts();
        const std::uint64_t place = ahead ? 2 : 1;
        const auto handle = service.get_or_create({place, asked_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(asked_, ahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).close;
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (const int id : {0, 1}) register_security_eval(id, asked_, input_tf_, id == 1, false);
    }
    // A generated script keeps a second value of a request, and asks which one to read.
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || id == 1) current_[place] = bar.close;
        if (current_request_delivery(id).eligible) selected_[place] = current_[place];
    }
    void on_source_bar(const Bar&) override {
        Looks look{};
        for (const int id : {0, 1}) {
            const auto place = static_cast<std::size_t>(id);
            const bool selected = current_request_read(id).action == source::PineRequestReadAction::Selected;
            look[place] = selected ? selected_[place] : current_[place];
            look[place + 2] = made(id == 1);
        }
        looks.push_back(look);
    }

    const std::string asked_;
    std::array<double, 2> current_{}, selected_{};
};

bool check(const Market& market, const Chart& chart, bool ended, bool told) {
    const auto at = [&](Stamp date, int minutes) { return (date * 1440 - market.ahead_of_utc + minutes) * 60'000; };
    std::vector<Bar> rows, file;
    std::vector<std::pair<Stamp, Stamp>> bars;     // the first and the last date of each chart bar
    std::vector<std::pair<Stamp, double>> closes;  // by date
    for (Stamp date = file_begins, before = 0; date <= last_date; ++date) {
        if (!trades(date)) continue;
        auto evening = date - 1;
        if (market.joined) {
            for (auto off = evening; !trades(off); --off)
                if (weekday(off) < 5) evening = off - 1;
        } else {
            while (!trades(evening)) --evening;
        }
        const auto number = static_cast<double>(closes.size() + 1);
        const Bar day{number, number + 0.5, number, number + 0.5, 1, at(evening, market.evening)};
        const auto join = [&](std::vector<Bar>& made, const std::string& timeframe) -> Bar& {
            if (made.empty() || period(timeframe, before) != period(timeframe, date)) made.push_back(day);
            made.back().high = made.back().close = day.close;
            return made.back();
        };
        join(file, chart.asked).timestamp = at(date, market.closes);
        if (date >= chart_begins) {
            Bar& row = join(rows, chart.timeframe);
            if (ended) row.timestamp = at(date, market.closes);
            if (bars.size() < rows.size()) bars.emplace_back(date, date);
            bars.back().second = date;
        }
        closes.emplace_back(date, day.close);
        before = date;
    }
    const std::string name = std::string("[") + market.hours + ", a chart of \"" + chart.timeframe + "\" at its "
        + (ended ? "closes" : "openings") + ", \"" + chart.asked + "\" on file at its closes, "
        + (told ? "told of the days off" : "nobody told") + "] ";
    Script script(market, chart.asked);
    bool ready = script.set_native_security_feed(chart.asked, file.data(), static_cast<int>(file.size()));
    for (const auto date : days_off) {
        const auto day = native_calendar::native_civil_date(date);
        if (told) ready = ready && script.add_session_holiday(
            static_cast<int>(day.year * 10000 + day.month * 100 + day.day));
    }
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), chart.timeframe, chart.timeframe);
    if (!ready || !script.last_error().empty() || script.looks.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << script.looks.size() << " chart bars of " << bars.size() << ", '"
                  << script.last_error() << "'\n";
        return false;
    }
    // The close of the last date ahead of this one.
    const auto close_ahead_of = [&](Stamp date) {
        double close = 0;
        for (const auto& day : closes)
            if (day.first < date) close = day.second;
        return close;
    };
    bool ok = true;
    for (std::size_t way = 0; way < Looks{}.size(); ++way) {
        std::size_t wrong = 0;
        std::string first;
        for (std::size_t bar = 0; bar < bars.size(); ++bar) {
            // The period that is over with the chart bar ends ahead of that of the next date. The one that holds the
            // chart bar's first day ends ahead of the first date that lies in another one.
            const bool ahead = way % 2 == 1;
            auto next = ahead ? bars[bar].first + 1 : bars[bar].second + 1;
            while (ahead ? period(chart.asked, next) == period(chart.asked, bars[bar].first) : !trades(next)) ++next;
            // What was over ahead of the chart's data isn't asked here.
            if (!ahead && period(chart.asked, next) == period(chart.asked, chart_begins)) continue;
            const double right = close_ahead_of(period(chart.asked, next)), got = script.looks[bar][way];
            if (got == right || wrong++) continue;
            first = "first " + std::to_string(bar + 1) + ": expected " + std::to_string(right) + ", got "
                + std::to_string(got);
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "FAIL " << name << (way % 2 ? "with lookahead" : "without it")
                  << (way < 2 ? "" : ", made while it runs") << ": " << wrong << " of " << bars.size()
                  << " chart bars, " << first << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const Chart& chart : charts)
            for (const bool ended : {false, true})
                for (const bool told : {false, true})
                    if (!ended || std::string(chart.timeframe) == "1D") ok &= check(market, chart, ended, told);
    return ok ? 0 : 1;
}
