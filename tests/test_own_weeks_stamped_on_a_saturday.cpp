#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The exchange can cut its days at one time by UTC, an hour behind the opening in New York's summer. A Sunday's evening
// has an hour of its own there, and the bar of that day is stamped on the Saturday. "A week or a month takes the stamp
// of its first date" (docs/pages/mtf.md), so a week begins with this stamp, and a month whose first date is a Monday,
// too. By the hours the stamp still lies in the chart bar of the week or the month before.
//
// A chart of weeks or of months that the run joins from such days asks for its own timeframe. There "bars installed for
// this timeframe go first" (the same page): each chart bar shows the exchange's bar for its own week or month, with
// lookahead and without it, and never the one for the next, whose prices are still to come. That is so for a request in
// the script's text and for one that the script makes while it runs. A chart of weeks can also be joined from days of
// whole sessions, and none of these has that stamp. In winter the cut lies at the opening, and no day is short.
//
// The dates and the prices are made up: the hours count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Held = std::pair<int, int>;  // the numbers of the first and the last hour of a bar

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
constexpr Stamp in_2029(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
// A Monday and a Friday. October begins with a Monday.
constexpr Stamp first = in_2029(8, 6), last = in_2029(12, 14);
constexpr Stamp clocks_back = in_2029(11, 4);

// So many hours behind midnight on this date, by the exchange's clock.
Stamp by_clock(Stamp date, int hours) {
    const bool summer = date < clocks_back || (date == clocks_back && hours < 2);
    return (date * 24 + hours + (summer ? 4 : 5)) * hour;
}

struct Market {
    const char* hours;
    int opens;  // on the evening before the date of the session. Each closes at 17:00
    int cut;    // when the exchange cuts its days by UTC
};
constexpr Market markets[]{{"1700-1700", 17, 22}, {"1800-1700:23456", 18, 23}};

struct Data {
    std::vector<Bar> days, sessions, weeks, months;
};
Data data_of(const Market& market) {
    Data out;
    int number = 0;
    Stamp day_before = -1, week_before = -1, month_before = -1;
    const auto add = [](std::vector<Bar>& bars, const Bar& row, bool begins, Stamp stamp) {
        if (begins) {
            bars.push_back(row);
            bars.back().timestamp = stamp;
            return;
        }
        bars.back().high = bars.back().close = row.close;
        bars.back().volume += row.volume;
    };
    for (Stamp date = first; date <= last; ++date) {
        if ((date - first) % 7 > 4) continue;
        const Stamp week = (date - first) / 7, month = native_calendar::native_civil_date(date).month;
        const Stamp opens = by_clock(date - 1, market.opens);
        for (Stamp at = opens; at < by_clock(date, 17); at += hour) {
            const Stamp day = (at - market.cut * hour) / whole_day, stamp = day * whole_day + market.cut * hour;
            const auto price = static_cast<double>(++number);
            const Bar row{price, price, price, price, 1, at};
            const bool begins = day != day_before;
            add(out.days, row, begins, stamp);
            add(out.sessions, row, at == opens, opens);
            // A day belongs to the week and to the month of its first hour.
            add(out.weeks, row, begins && week != week_before, stamp);
            add(out.months, row, begins && month != month_before, stamp);
            if (!begins) continue;
            day_before = day;
            week_before = week;
            month_before = month;
        }
    }
    return out;
}

Held held(const Bar& bar) { return {static_cast<int>(bar.open), static_cast<int>(bar.close)}; }

struct Script final : source::PineStrategyHost {
    const std::string asked;
    const bool during, ahead;  // whether the request is made while the script runs, and with lookahead
    std::vector<Held> reads, rows;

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

    Script(const char* hours, std::string timeframe, bool made, bool lookahead)
        : asked(std::move(timeframe)), during(made), ahead(lookahead) {
        set_syminfo_type("forex");
        set_syminfo_timezone("America/New_York");
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!during) register_security_eval(0, asked, input_tf_, ahead, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete || ahead) now_ = held(bar);
    }
    void on_source_bar(const Bar& bar) override {
        if (during) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({std::uint64_t{0}, asked, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(asked, ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_ = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
        rows.push_back(held(bar));
    }

    Held now_{};
};

// `cut`: whether the chart is joined from the days that the exchange cuts, or from whole sessions.
bool check(const Market& market, bool of_weeks, bool cut, bool during, bool ahead) {
    const Data data = data_of(market);
    const auto &file = of_weeks ? data.weeks : data.months, &rows = cut ? data.days : data.sessions;
    const std::string asked = of_weeks ? "W" : "M", chart = "1" + asked;
    const auto name = std::string(market.hours) + ", a " + chart + (cut ? " chart, " : " chart of whole sessions, ")
        + (during ? "made while it runs, " : "written in the script, ") + (ahead ? "with" : "without") + " lookahead";
    Script script(market.hours, asked, during, ahead);
    if (script.set_native_security_feed(asked, file.data(), static_cast<int>(file.size())))
        script.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
    if (!script.last_error().empty() || script.reads.size() + 1 < file.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << file.size() << " chart bars and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0;
    // The data begin and end inside a month, and nothing tells of the last bar whether it goes on.
    for (std::size_t at = 1; at + 1 < script.reads.size(); ++at) {
        const int begins = script.rows[at].first;
        const Bar* own = file.data();
        while (held(*own).second < begins) ++own;  // the exchange's bar with the chart bar's first hour
        const Held want = held(*own), &got = script.reads[at];
        if (got == want || wrong++) continue;
        std::cerr << "FAIL [" << name << "] on the chart bar of the hours " << begins << " to "
                  << script.rows[at].second << ": expected " << want.first << " to " << want.second << ", got "
                  << got.first << " to " << got.second;
    }
    if (wrong) std::cerr << "; wrong on " << wrong << " of " << script.reads.size() << " chart bars\n";
    return !wrong;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const bool during : {false, true})
            for (const bool ahead : {false, true}) {
                for (const bool of_weeks : {true, false}) ok &= check(market, of_weeks, true, during, ahead);
                ok &= check(market, true, false, during, ahead);
            }
    return ok ? 0 : 1;
}
