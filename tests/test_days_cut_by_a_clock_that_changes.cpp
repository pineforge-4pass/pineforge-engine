#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A file can cut the days of a market at the midnight of a place that changes its clocks. London's midnight is 00:00 by
// UTC in winter and 23:00 in summer. In New York that is 19:00, and 20:00 in the weeks between the changes of the two.
// A stamp at 00:00 by UTC carries only a date by itself, and one an hour ahead of it doesn't. But "where the hours
// leave no close between two days, as `24x7` and `1700-1700`, a bar that is cut lasts from its stamp to the next one"
// (docs/pages/mtf.md), with either stamp and over both changes. So a request without lookahead shows each day on the
// chart bar with its last row, and never ahead of that price.
//
// That is so whether the data begin in summer, in winter or between two changes of clocks, with a list of all trading
// days and without one, and for a request in the script's text as for one that the script makes while it runs. A file
// can cut its days by the exchange's own clock at 19:00, too, and that is 00:00 by UTC in winter alone as well.
//
// The data begin inside a day of the file, and a Sunday has only the first hours of Monday's session. Each of these is
// a short bar on file, and "no hours and no list end it sooner" (the same page) than the next stamp, nor later. So it
// shows when it is over, as any other one does, also with data from summer alone. The file can stamp its days with
// these midnights themselves. That of a Sunday lies on the Saturday by New York's clock then, and nothing trades there.
//
// The file can also stamp each day with its first row. In a thin market none may trade in the hour behind the cut. Then
// that stamp lies later, and the day in front still ends with the cut. It is so in the first days of the data, too,
// where no earlier day has shown the time of the cut, and for a day whose two neighbours are stamped later. Such a day
// "waits for the chart bar that reaches its end, or for the first one behind it" (docs/pages/timeframes.md). Without a
// list the run can't tell that the row behind a day is missing, and there it can be the first one behind it. The clocks
// can also change right behind the first days. Midnight in Berlin is 23:00 by UTC in winter and 22:00 in summer. Then
// the time that the later days show is an hour off for the first ones, and nothing tells where in the hole behind a day
// the file has cut. That day can wait in the same way, but it never shows ahead of its last price. All that is so, too,
// if the file leaves the short days out. "Then the evening belongs to Monday's bar, and Friday's ends on Friday"
// (docs/pages/mtf.md).
//
// The dates and the prices are made up: the rows of an hour count from 1 on, and each trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
constexpr Stamp in_2029(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
constexpr Stamp a_monday = in_2029(1, 1);

// From when to when a place has its summer time.
struct Summer {
    Stamp from, until;
    constexpr bool holds(Stamp at) const { return from <= at && at < until; }
};
constexpr Summer new_york{in_2029(3, 11) * whole_day + 7 * hour, in_2029(11, 4) * whole_day + 6 * hour};
constexpr Summer europe{in_2029(3, 25) * whole_day + hour, in_2029(10, 28) * whole_day + hour};

struct Scene {
    const char* cut;       // where each day of the file begins
    int behind;            // so many hours that is behind midnight by UTC in winter, and one less in this summer
    const Summer& clock;
    const char* begins;    // when the data do
    Stamp first, last;     // their first date and the last one
    Stamp holes[2] = {0, 0};   // the days of the file that have no row in their first hour
    bool changes = false;  // whether the clocks change behind the first days, one of which has such a hole
    bool midnights = false;  // whether the file stamps each day where it begins, and not with its first row

    // The day of the file that holds `at`, and whether that lies in its first hour.
    constexpr Stamp counted(Stamp at) const { return at - behind * hour + (clock.holds(at) ? hour : 0); }
    constexpr bool misses(Stamp at) const {
        const Stamp day = counted(at) / whole_day;
        return counted(at) % whole_day < hour && (day == holes[0] || day == holes[1]);
    }
    // When this day of the file begins.
    constexpr Stamp midnight(Stamp day) const {
        const Stamp in_winter = day * whole_day + behind * hour;
        return clock.holds(in_winter) ? in_winter - hour : in_winter;
    }
};

struct Script final : source::PineStrategyHost {
    const bool during;  // whether the request is made while the script runs
    std::vector<double> reads;  // the close that it shows, 0 for none

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        double value = 0;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete) value = bar.close;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    explicit Script(bool made) : during(made) {
        set_syminfo_type("forex");
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("1700-1700");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!during) register_security_eval(0, "D", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) now_ = bar.close;
    }
    void on_source_bar(const Bar&) override {
        if (during) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({1, "D", service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor("D", false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_ = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
    }

    double now_ = 0;
};

struct Market {
    std::vector<Bar> rows;
    std::vector<Stamp> opens;  // for each row, when its date opens
    SessionDates list;
    std::vector<Bar> file;
    std::vector<std::size_t> behind;  // how many rows there are up to the end of each of these days
};

// A date trades from 17:00 on the evening before. That is 22:00 by UTC in New York's winter and 21:00 in its summer.
// Without its `short_days` the file has these up to three rows in the bar of the next day.
Market market_of(const Scene& scene, bool short_days) {
    Market market;
    Stamp before = 0;  // the day of the file in front
    for (Stamp date = scene.first; date <= scene.last; ++date) {
        if ((date - a_monday) % 7 > 4) continue;
        const Stamp evening = date * whole_day - 2 * hour, opens = new_york.holds(evening) ? evening - hour : evening;
        market.list.emplace_back(opens, opens + whole_day);
        for (Stamp at = opens; at < opens + whole_day; at += hour) {
            if (scene.misses(at)) continue;
            const auto price = static_cast<double>(market.rows.size() + 1);
            market.rows.push_back({price, price, price, price, 1, at});
            market.opens.push_back(opens);
            const Stamp there = scene.counted(at) / whole_day;
            const bool goes_on = !market.file.empty()
                && (there == before || (!short_days && market.file.back().volume < 4));
            before = there;
            if (goes_on) {
                market.file.back().high = market.file.back().close = price;
                market.file.back().volume += 1;
            } else {
                market.file.push_back(market.rows.back());
                if (scene.midnights) market.file.back().timestamp = scene.midnight(there);
                market.behind.push_back(0);
            }
            market.behind.back() = market.rows.size();
        }
    }
    return market;
}

// Whether "D" shows the newest day that is over, and nothing ahead of the first one, on a chart whose bars take so many
// hours. Four hours can hold a short day and the first rows of the next one.
bool check(const Scene& scene, bool short_days, int chart_hours, bool listed, bool during) {
    const auto market = market_of(scene, short_days);
    Script script(during);
    if ((!listed || script.set_symbol_calendar(market.list))
        && script.set_native_security_feed("1D", market.file.data(), static_cast<int>(market.file.size())))
        script.run(market.rows.data(), static_cast<int>(market.rows.size()), "60", std::to_string(60 * chart_hours));
    const auto name = std::string("days cut at ") + scene.cut + ", data from " + scene.begins
        + (short_days ? "" : ", no short days on file") + ", a chart of " + std::to_string(chart_hours)
        + (listed ? " hours, all days listed" : " hours")
        + (during ? ", made while it runs" : ", written in the script");
    // The chart counts its bars from the opening of each date.
    const auto chart_bar = [&](std::size_t row) {
        const Stamp opens = market.opens[row], width = chart_hours * hour;
        return opens + (market.rows[row].timestamp - opens) / width * width;
    };
    std::vector<std::size_t> ends;  // how many rows there are up to the end of each chart bar
    for (std::size_t row = 0; row < market.rows.size(); ++row) {
        if (!row || chart_bar(row) != chart_bar(row - 1)) ends.push_back(0);
        ends.back() = row + 1;
    }
    if (!script.last_error().empty() || script.reads.size() != ends.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << ends.size() << " chart bars and no error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0;
    for (std::size_t at = 0; at + 1 < ends.size(); ++at) {
        std::size_t over = 0;
        while (market.behind[over] <= ends[at]) ++over;
        const auto rows = over ? market.behind[over - 1] : 0;
        const Stamp hole = over ? market.rows[rows].timestamp - market.rows[rows - 1].timestamp - hour : 0;
        const bool waits = rows == ends[at] && 0 < hole && hole < whole_day && (!listed || scene.changes);
        const double want = over ? market.file[over - 1].close : 0, got = script.reads[at];
        if (got == want || (waits && got < want) || wrong++) continue;
        std::cerr << "FAIL [" << name << "] on the rows " << (at ? ends[at - 1] : 0) + 1 << " to " << ends[at]
                  << ": expected the day that closes at " << want << ", got " << got;
    }
    if (wrong) std::cerr << "; wrong on " << wrong << " of " << ends.size() - 1 << " chart bars\n";
    return !wrong;
}
}  // namespace

int main() {
    constexpr const char *london = "midnight in London", *berlin = "midnight in Berlin", *here = "19:00 in New York";
    constexpr Scene scenes[]{
        {london, 0, europe, "winter on", in_2029(2, 19), in_2029(4, 13)},
        {london, 0, europe, "between the changes in March on", in_2029(3, 12), in_2029(4, 13)},
        {london, 0, europe, "summer on", in_2029(10, 8), in_2029(11, 23)},
        {london, 0, europe, "between the changes in autumn on", in_2029(10, 29), in_2029(11, 23)},
        {here, 0, new_york, "winter on", in_2029(2, 19), in_2029(4, 13)},
        {here, 0, new_york, "summer on", in_2029(10, 8), in_2029(11, 23)},
        {london, 0, europe, "a Monday in June on, stamped with these midnights", in_2029(6, 4), in_2029(6, 22),
         {0, 0}, false, true},
        {london, 0, europe, "a Monday in June on, Tuesday with a late first row", in_2029(6, 4), in_2029(6, 22),
         {in_2029(6, 5), 0}},
        {london, 0, europe, "a Monday in June on, it and Wednesday with late first rows", in_2029(6, 4), in_2029(6, 22),
         {in_2029(6, 4), in_2029(6, 6)}},
        {berlin, -1, europe, "two days ahead of the change in March on, the first one with a late first row",
         in_2029(3, 22), in_2029(4, 13), {in_2029(3, 22), 0}, true},
        {berlin, -1, europe, "two days ahead of the change in March on, the second one with a late first row",
         in_2029(3, 22), in_2029(4, 13), {in_2029(3, 23), 0}, true},
        {berlin, -1, europe, "two days ahead of the change in October on, the first one with a late first row",
         in_2029(10, 25), in_2029(11, 16), {in_2029(10, 25), 0}, true}};
    bool ok = true;
    for (const Scene& scene : scenes)
        for (const bool short_days : {true, false}) {
            if (!short_days && !scene.holes[0]) continue;  // the late first rows alone ask for such a file, too
            for (const int chart_hours : {1, 4})
                for (const bool listed : {false, true})
                    for (const bool during : {false, true}) ok &= check(scene, short_days, chart_hours, listed, during);
        }
    return ok ? 0 : 1;
}
