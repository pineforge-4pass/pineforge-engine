#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "Where a file stamps its weeks or months on the last date of the one before ... each counts for the next one and
// is over with it at the latest" (docs/pages/mtf.md). No later stamp says it of the last bar on file. Two such files:
// A month opens with the evening ahead of a Monday that is off and is the last date of the month before. By the hours
// this evening still counts for the old month. The week that opens with it has only days of the new one.
// Round the clock, weeks go from Sunday to Saturday, and the hours count a Sunday for the week before.
// And a stamp "can lie in the last hour of the day before, too, behind the opening of that day's last row" (the same
// page): with a night apart from the day, a week opens with Friday's night and is stamped ahead of it, inside Friday's
// day. That goes for all weeks on file, also for those from before the chart and behind its end. Where the prices tell
// nothing "each bar shows from its stamp on", so it opens with that night as well. But whole weeks that are stamped
// inside their Monday have the price at which Monday's day opens, and open with that. And a midnight only names a date.
// Without lookahead no bar must show before it has ended, and with it a request "gives the final value of its period on
// every chart bar that opens in the period, from the first one on" (the same page). The dates and the prices are made
// up: a row closes at its number.
// Release 1.16.0 shows the last close on file too early: 200 for 100 on row 6 of the months, 300 for 200 on row 16 of
// the coin and 480 for 385 on row 299 of the weeks from a night on. Main has April a week late (0 on row 4), or by the
// list the last close two weeks early (200 on row 5). With lookahead it never shows May (100 on row 5) and the coin's
// last week (21 on row 16). It makes a week of the first Friday's night alone (114 on row 14), and the `time` of such
// weeks is their stamp, two hours early.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute, day_ms = 24 * hour;
constexpr Stamp sunday = native_calendar::native_civil_days(2029, 4, 1) * day_ms;

struct Scene {
    std::string name, hours, zone, type, unit, chart;
    std::vector<Bar> rows, file, days;          // `days`: the exchange's own days beside hours
    std::vector<std::pair<Stamp, Stamp>> list;  // all trading days of the rows, or none where they name other weeks
    // What a request shows on each row, without lookahead and with it. Each second price is allowed as well.
    std::vector<std::pair<int, int>> ended, whole;
    std::vector<Stamp> opens;  // of the bars on file, where the `time` of a request is compared, too
    bool history = false;      // whether the requests begin with the file and not with the chart
};

Bar at_price(double price, Stamp stamp) { return {price, price, price, price, 1, stamp}; }
void add_to(Bar& bar, double price) {
    bar.high = bar.close = price;
    ++bar.volume;
}

// Seven weeks from Monday 2 April on. A day opens at 17:00 on the evening before its date, five hours behind UTC, and
// closes at 16:00. Monday 30 April is off, and May opens on file with the evening before it.
Scene month_from_an_evening() {
    Scene out{"a month from the evening of a day off on", "1700-1600", "Etc/GMT+5", "futures", "M", "1W"};
    const Stamp opens = sunday + 22 * hour;
    for (int day = 0; day < 49; ++day) {
        const int week = day / 7, april = week < 3 ? 0 : 100, month = week < 4 ? 100 : 200;
        if (day % 7 == 0) {
            out.rows.push_back(at_price(week + 1, opens + day * day_ms));
            out.ended.emplace_back(april, april);
            out.whole.emplace_back(month, month);
        }
        if (day % 7 < 5 && day != 28)
            out.list.emplace_back(opens + day * day_ms, opens + day * day_ms + 23 * hour);
    }
    out.file = {at_price(100, opens), at_price(200, opens + 28 * day_ms)};
    return out;
}

// Three weeks from Sunday 1 April on, up to a Saturday. By the hours such a week ends with the Sunday behind it.
Scene weeks_from_sunday() {
    Scene out{"weeks from Sunday to Saturday", "24x7", "UTC", "crypto", "W", "1D"};
    for (int day = 0; day < 21; ++day) {
        const Stamp opens = sunday + day * day_ms;
        const int before = day / 7 * 100, own = before + 100;
        out.rows.push_back(at_price(day + 1, opens));
        if (day % 7 == 0) out.file.push_back(at_price(own, opens));
        out.ended.emplace_back((day + 1) / 7 * 100, before);
        out.whole.emplace_back(own, day % 7 ? own : before);
    }
    return out;
}

struct Weeks {
    const char* name;
    int later = 0;     // how many days behind those of their first dates the stamps lie
    double apart = 0;  // how far the opening prices lie from those of the rows, as in a file of another source
    int before = 0;    // how many weeks lie ahead of the one with whose Wednesday the rows begin; one lies behind them
    int begins = 0;    // with which date: 0 is Friday's, 3 Monday's, where another place's midnight cuts the weeks
    int listed = 0;    // how many weeks the list of all trading days goes on behind the rows
};

// Weeks of rows of an hour, eight hours ahead of UTC. A trading day has the night from 15:00 to 5:00 and the day from
// 8:45 to 13:45 behind it, and Monday's night is Friday's. The files begin a day at 13:00, so Friday's night has one
// for itself, and a week has the stamp of its first day.
Scene weeks_from_a_night(const Weeks& made) {
    Scene out{made.name, "1500-0500,0845-1345", "Etc/GMT-8", "futures", "W", "60"};
    out.history = made.before > 0;
    const int first = made.before ? 7 * made.before + 4 : made.begins;
    const int end = 7 * (made.before + 4) + made.begins, filed = made.before ? end + 7 : end;
    int number = 100;
    for (int date = made.begins; date < std::max(filed, end + 7 * made.listed); ++date) {
        const Stamp stamp = sunday - 2 * day_ms + 5 * hour + date * day_ms;
        const int weekday = date % 7;  // Friday is the first one, and Sunday has Monday's day
        bool begins_day = !made.later && made.apart == 0, begins_week = weekday == made.begins;
        const auto add = [&](Stamp opens, int count) {
            for (int at = 0; date < filed && at < count; ++at) {
                ++number;
                if (begins_day) out.days.push_back(at_price(number, stamp));
                else if (!out.days.empty()) add_to(out.days.back(), number);
                if (begins_week) {
                    out.file.push_back(at_price(number, stamp + made.later * day_ms));
                    out.file.back().open = out.file.back().low = number - made.apart;
                    if (!made.begins) out.opens.push_back(opens);  // a week that is cut there has its stamp as `time`
                } else {
                    add_to(out.file.back(), number);
                }
                begins_day = begins_week = false;
                if (date < first || date >= end) continue;
                const int ended = 100 + (number - 100) / 95 * 95, whole = 195 + (number - 101) / 95 * 95;
                out.rows.push_back(at_price(number, opens + at * hour));
                out.ended.emplace_back(ended > 100 ? ended : 0, ended > 100 ? ended : 0);
                out.whole.emplace_back(whole, whole);
            }
        };
        const Stamp night = stamp + 2 * hour, day = stamp + 19 * hour + 45 * minute;
        const bool listed = date >= first && date < end + 7 * made.listed;
        if (weekday == 0 || weekday > 2) {
            add(night, 14);
            if (listed) out.list.emplace_back(night, night);
        }
        if (weekday > 1) {
            add(day, 5);
            if (listed) out.list.back().second = day + 5 * hour;
        }
    }
    return out;
}

// Four weeks on a chart of 1440 minutes. A day opens at 17:00 on the evening before its date, five hours behind UTC,
// and has one row. The weeks have the stamp of Monday's midnight, and opening prices of another source.
Scene weeks_by_their_date() {
    Scene out{"weeks stamped at Monday's midnight", "1700-1700", "Etc/GMT+5", "futures", "W", "1440"};
    for (int week = 0; week < 4; ++week) {
        const int before = week ? 100 + 5 * week : 0, own = 105 + 5 * week;
        for (int day = 0; day < 5; ++day) {
            const Stamp opens = sunday + (7 * week + day) * day_ms + 22 * hour;
            const int number = own - 4 + day;
            out.rows.push_back(at_price(number, opens));
            if (day) add_to(out.file.back(), number);
            else out.file.push_back(at_price(number, opens + 7 * hour));
            out.ended.emplace_back(before, day < 4 ? before : own);
            out.whole.emplace_back(own, own);
        }
        out.file.back().open = out.file.back().low = own - 4.5;
    }
    return out;
}

struct Shown {
    int price = 0;
    Stamp opens = 0;
};

struct Script final : source::PineStrategyHost {
    const std::string unit;
    const bool during;  // whether the requests are made while the script runs
    std::vector<Shown> ended, whole;

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Shown value;

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) value = {static_cast<int>(bar.close), bar.timestamp};
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const Scene& scene, bool made) : unit(scene.unit), during(made) {
        set_syminfo_type(scene.type);
        set_syminfo_timezone(scene.zone);
        set_syminfo_session(scene.hours);
        if (scene.history)
            set_syminfo_metadata("security_range_start_ms", static_cast<double>(scene.file.front().timestamp));
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; !during && id < 2; ++id) register_security_eval(id, unit, input_tf_, id == 1, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == 1) now_[id] = {static_cast<int>(bar.close), bar.timestamp};
    }
    void on_source_bar(const Bar&) override {
        for (std::uint64_t id = 0; during && id < 2; ++id) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({id, unit, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(unit, id == 1, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[id] = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        ended.push_back(now_[0]);
        whole.push_back(now_[1]);
    }

    Shown now_[2];
};

bool check(const Scene& scene, bool listed, bool during) {
    const auto name = scene.name + (listed ? ", all days listed" : "")
        + (during ? ", made while it runs" : ", written in the script");
    const auto count = [](const auto& all) { return static_cast<int>(all.size()); };
    Script script(scene, during);
    if ((!listed || script.set_symbol_calendar(scene.list))
        && (scene.days.empty() || script.set_native_security_feed("D", scene.days.data(), count(scene.days)))
        && script.set_native_security_feed(scene.unit, scene.file.data(), count(scene.file)))
        script.run(scene.rows.data(), count(scene.rows), scene.chart, scene.chart);
    if (!script.last_error().empty() || script.ended.size() != scene.rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << scene.rows.size() << " chart bars and no error, got "
                  << script.ended.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto compare = [&](const char* how, const std::vector<Shown>& got, const auto& expected, std::size_t until) {
        std::size_t wrong = 0;
        for (std::size_t at = 0; at < until; ++at) {
            // A price below 100 is one of the chart's own rows, as for a week in front of the file.
            const int price = got[at].price < 100 ? 0 : got[at].price;
            const auto [own, other] = expected[at];
            const auto bar = std::find_if(scene.file.begin(), scene.file.end(),
                                          [price](const Bar& one) { return one.close == price; });
            const Stamp opens = scene.opens.empty() || bar == scene.file.end()
                ? got[at].opens : scene.opens[static_cast<std::size_t>(bar - scene.file.begin())];
            if (((price == own || price == other) && got[at].opens == opens) || wrong++) continue;
            std::cerr << "FAIL [" << name << how << "] on row " << at + 1 << ": expected " << own;
            if (other != own) std::cerr << " or " << other;
            std::cerr << ", got " << got[at].price;
            if (got[at].opens != opens)
                std::cerr << " with a time " << (got[at].opens - opens) / minute << " minutes behind the opening";
        }
        if (wrong) std::cerr << "; wrong on " << wrong << " of " << until << " rows\n";
        ok &= !wrong;
    };
    // Nothing tells whether the bar that the data end with goes on.
    compare("", script.ended, scene.ended, scene.rows.size() - 1);
    compare(", with lookahead", script.whole, scene.whole, scene.rows.size());
    return ok;
}
}  // namespace

int main() {
    const std::vector<Scene> scenes{
        month_from_an_evening(),
        weeks_from_sunday(),
        weeks_from_a_night({"weeks from Friday's night on"}),
        weeks_from_a_night({"weeks from Monday's night on", 0, 0, 0, 3, 2}),
        weeks_from_a_night({"weeks from Friday's night on, prices of another source", 0, 0.5}),
        weeks_from_a_night({"weeks from Friday's night on, from before the chart to behind it", 0, 0, 3}),
        weeks_from_a_night({"whole weeks stamped inside their Monday", 3}),
        weeks_by_their_date(),
    };
    bool ok = true;
    for (const Scene& scene : scenes)
        for (const bool listed : {false, true})
            for (const bool during : {false, true})
                if (!listed || !scene.list.empty()) ok &= check(scene, listed, during);
    return ok ? 0 : 1;
}
