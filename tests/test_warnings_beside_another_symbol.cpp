#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Two things about a chart's bars can show a script the prices of another symbol too early, and the run tells each of
// them once (docs/pages/report-schema.md). Bars longer than an hour don't show that their market closed early on a day,
// so the run says so where nobody has named a day: `other_symbol_beside_daily_bars`. And bars within the day can carry
// the time of their end, which the run takes for their opening: `bars_stamped_at_their_end`, in the place of
// `bars_outside_named_hours`. It sees that by three signs together: no bar stands at an opening, on nine of ten days
// one stands at the close, and on most days the first one stands at most one bar behind the opening. Days without a
// close between them are one stretch here, as the week of 1700-1700. The dates are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// The hours of a market, in minutes from the midnight of a day's own date. An evening before it is negative.
struct Hours {
    const char* text;
    int opens, closes;
};
constexpr Hours share{"0930-1600", 570, 960}, night{"1800-1700", -360, 1020}, no_gap{"1700-1700", -420, 1020};
constexpr Hours always{"24x7", 0, 1440};

// The zone lies five hours behind UTC. Day 0 is Monday, 1 January 2029, and every weekday trades: four weeks of them.
constexpr const char* zone = "Etc/GMT+5";
constexpr std::int64_t first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr int all_days = 20;
constexpr Stamp at(int day, int minutes) {
    return ((first_date + day / 5 * 7 + day % 5) * 1440 + minutes + 300) * Stamp{60'000};
}

enum class Way { written, ahead, array, made, made_ahead, unread };  // how the script reads the other symbol
enum class Told { nothing, day_off, short_day, all_days };           // what the run knows about the chart's days
enum class Fills { next_bar, at_the_close, behind_a_fill, at_every_tick };

struct Row {
    Hours hours = share;
    std::string input = "30", chart = "30";
    int length = 30;              // of an input bar in minutes, or 0 for a day
    bool ends = false;            // each is stamped where it ends
    std::vector<int> short_days;  // these close three hours early, and nobody has told the run
    bool one_at_an_opening = false;
    int days = all_days, missing = 0;  // so many days are on file, but for so many bars at either end
    bool finer = false;                // quarters of an hour beside half hours, which close with every second one
    const char *other_hours = "24x7", *other_zone = "UTC";
    bool another_like_chart = false;  // the script reads a symbol with the chart's own hours first
    Way way = Way::written;
    Told told = Told::nothing;
    Fills fills = Fills::next_bar;
};

const std::string other = "TEST:OTHER", like = "TEST:LIKE";

struct Script final : source::PineStrategyHost {
    const Row& row;
    int calculated = 0;

    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [](const Bar&, bool) {}, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    explicit Script(const Row& played) : row(played) {
        set_syminfo_type("stock");
        set_syminfo_timezone(zone);
        set_syminfo_session(row.hours.text);
        source::PineStrategyConfig config;
        config.process_orders_on_close = row.fills == Fills::at_the_close;
        config.calc_on_order_fills = row.fills == Fills::behind_a_fill;
        if (row.fills == Fills::at_every_tick) {
            config.calc_on_every_history_tick = config.src_series_active = true;
            config.varip_storage = source::PineVaripStorage::OutsideStore;
        }
        configure_pine_strategy(config);
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (row.another_like_chart) register_security_eval(0, like, std::string("60"), input_tf_, false, false, false);
        if (row.way == Way::array) register_security_lower_tf_eval(1, other, std::string("60"), input_tf_);
        if (row.way == Way::written || row.way == Way::ahead)
            register_security_eval(1, other, std::string("60"), input_tf_, row.way == Way::ahead, false, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override {
        if (row.way == Way::made || row.way == Way::made_ahead) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({1, "60", service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(
                    other, std::string("60"), row.way == Way::made_ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
        }
        ++calculated;
    }
};

int close_of(const Row& row, int day) {
    const auto& early = row.short_days;
    return row.hours.closes - (std::find(early.begin(), early.end(), day) == early.end() ? 0 : 180);
}

std::vector<Bar> bars_of(const Row& row) {
    std::vector<Bar> bars;
    const auto add = [&](Stamp stamp) {
        const auto price = static_cast<double>(bars.size() + 1);
        bars.push_back({price, price, price, price, 1, stamp});
    };
    for (int day = 0; day < row.days; ++day) {
        const int closes = close_of(row, day), length = row.length ? row.length : closes - row.hours.opens;
        if (row.one_at_an_opening && day == 9) add(at(day, row.hours.opens));
        for (int opens = row.hours.opens; opens < closes; opens += length)
            add(at(day, row.ends ? std::min(opens + length, closes) : opens));
    }
    return std::vector<Bar>(bars.begin() + row.missing, bars.end() - row.missing);
}

int count(const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); }

// What the run tells about the two, and about bars outside the hours, whose place the second one takes. Of that one
// the hours it names count here, whatever else it says.
std::string told_by(Script& script) {
    std::string out;
    const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    for (auto warning : told.items) {
        const auto code = warning.at("code").text();
        if (code == "bars_outside_named_hours")
            warning.members["args"] = live::Json::object({{"session", warning.at("args").at("session")}});
        else if (code != "other_symbol_beside_daily_bars" && code != "bars_stamped_at_their_end")
            continue;
        out += (out.empty() ? "" : ",") + warning.dump();
    }
    return out;
}

bool check(const std::string& name, const Row& row, const std::string& expected) {
    const auto bars = bars_of(row);
    std::vector<Bar> hours;
    std::vector<Stamp> closes;
    for (Stamp time = at(0, 0) - 48 * 3'600'000; time < at(all_days - 1, 48 * 60); time += 3'600'000) {
        const auto price = static_cast<double>(hours.size() + 1);
        hours.push_back({price, price, price, price, 1, time});
        closes.push_back(time + 3'600'000);
    }
    Script script(row);
    bool taken = script.set_syminfo_string("tickerid", "TEST:CHART")
        && script.set_symbol_facts(other, "timezone", row.other_zone)
        && script.set_symbol_facts(other, "session", row.other_hours)
        && script.set_symbol_feed(other, "60", hours.data(), closes.data(), count(hours));
    if (row.another_like_chart)
        taken = taken && script.set_symbol_facts(like, "timezone", zone)
            && script.set_symbol_facts(like, "session", row.hours.text)
            && script.set_symbol_feed(like, "60", hours.data(), closes.data(), count(hours));
    if (row.finer) {
        std::vector<Bar> quarters;
        for (const Bar& bar : bars)
            for (const int back : {2, 1}) {
                const double price = back == 1 ? bar.close : bar.close - 0.5;
                quarters.push_back({price, price, price, price, 1, bar.timestamp - back * Stamp{900'000}});
            }
        taken = taken && script.set_aux_security_feed(quarters.data(), count(quarters), "15");
    }
    if (row.told == Told::day_off) taken = taken && script.add_session_holiday(20290219);
    if (row.told == Told::short_day) taken = taken && script.add_session_correction(20290220, "0930-1300");
    if (row.told == Told::all_days) {
        SessionDates listed;
        for (int day = 0; day < all_days; ++day)
            listed.emplace_back(at(day, row.hours.opens), at(day, row.hours.closes));
        taken = taken && script.set_symbol_calendar(std::move(listed));
    }
    if (taken) script.run(bars.data(), count(bars), row.input, row.chart);
    if (!taken || !script.last_error().empty() || script.calculated == 0) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run to its end, got " << script.calculated
                  << " calculations and '" << script.last_error() << "'\n";
        return false;
    }
    const auto got = told_by(script);
    if (got == expected) return true;
    std::cerr << "FAIL [" << name << "]: expected " << (expected.empty() ? "nothing" : expected) << ", got "
              << (got.empty() ? "nothing" : got) << '\n';
    return false;
}

std::string outside(const Hours& hours) {
    return std::string(R"({"args":{"session":")") + hours.text + R"("},"code":"bars_outside_named_hours"})";
}

// expectation corrected: "days off" -> all of them, also those ahead of the data, because beside a named one every
// other weekday counts as a trading day, and the first week and month begin with them (docs/pages/report-schema.md).
std::string beside_long_bars(const Hours& hours, bool fills_there = false) {
    return std::string(R"({"args":{"hint":"The chart's bars don't show days on which its market closed early. On such )"
                       R"(a day the script saw prices of the other symbol up to the usual close. Name all days off in )"
                       R"(session_holidays, also those of the same year ahead of your first bar, such as 1 January, )"
                       R"(and all short days with their hours in session_corrections.)")
        + (fills_there ? " An order of this script can fill in that same bar, so a trade of such a day may have used a "
                         "later price." : "")
        + R"(","session":")" + hours.text + R"(","symbol":"TEST:OTHER"},"code":"other_symbol_beside_daily_bars"})";
}

std::string stamped_at_ends(const Hours& hours, const std::string& time, int minutes) {
    const auto late = std::to_string(minutes);
    return R"({"args":{"first_time":")" + time + R"(","hint":"These results can't be trusted. The chart's bars carry )"
        + "the time of their end: the first one of a day stands at " + time + ", " + late + " minutes behind the "
          "opening. So every bar saw the other symbol one bar ahead. Give each bar the time of its opening: take its "
          R"(own length off. The last bar of a day can be shorter than the others.","minutes_late":)" + late
        + R"(,"session":")" + hours.text + R"("},"code":"bars_stamped_at_their_end"})";
}

std::string ends_by_prices(const Hours& hours) {
    return std::string(R"({"args":{"hint":"The chart's bars carry the time of their end: each one closes with the bar )"
                       R"(of the finer feed that ends at its stamp. The run takes a stamp for the opening, so its )"
                       R"(times are a bar late, and its requests show prices from behind a bar's close. Give each bar )"
                       R"(the time of its opening: take its own length off. The last bar of a day can be shorter than )"
                       R"(the others.","session":")")
        + hours.text + R"("},"code":"bars_stamped_at_their_end"})";
}
}  // namespace

int main() {
    struct Case {
        const char* name;
        std::function<void(Row&)> change;
        std::string expected;
    };
    bool ok = true;
    const auto play = [&](const std::string& chart, const Row& row, const std::vector<Case>& cases) {
        for (const auto& one : cases) {
            Row changed = row;
            one.change(changed);
            ok &= check(chart + ", " + one.name, changed, one.expected);
        }
    };

    Row days;
    days.input = days.chart = "1D";
    days.length = 0;
    play("days", days, {
        {"a request", [](Row&) {}, beside_long_bars(share)},
        {"an array", [](Row& row) { row.way = Way::array; }, beside_long_bars(share)},
        {"a request made while the script runs", [](Row& row) { row.way = Way::made; }, beside_long_bars(share)},
        {"with lookahead", [](Row& row) { row.way = Way::ahead; }, ""},
        {"with lookahead, made while the script runs", [](Row& row) { row.way = Way::made_ahead; }, ""},
        {"the other symbol is not read", [](Row& row) { row.way = Way::unread; }, ""},
        {"weeks", [](Row& row) { row.chart = "1W"; }, beside_long_bars(share)},
        {"joined from half hours", [](Row& row) { row.input = "30"; row.length = 30; }, beside_long_bars(share)},
        {"four hours", [](Row& row) { row.input = row.chart = "240"; row.length = 240; }, beside_long_bars(share)},
        {"an hour", [](Row& row) { row.input = row.chart = "60"; row.length = 60; }, ""},
        {"one day off is named", [](Row& row) { row.told = Told::day_off; }, ""},
        {"one short day is named", [](Row& row) { row.told = Told::short_day; }, ""},
        {"all trading days are named", [](Row& row) { row.told = Told::all_days; }, ""},
        {"the other symbol has the same hours", [](Row& row) {
            row.other_hours = share.text;
            row.other_zone = zone;
        }, ""},
        {"it has them in another zone", [](Row& row) { row.other_hours = share.text; }, beside_long_bars(share)},
        {"behind one with the same hours", [](Row& row) { row.another_like_chart = true; }, beside_long_bars(share)},
        {"no close between two days", [](Row& row) { row.hours = no_gap; }, beside_long_bars(no_gap)},
        {"round the clock", [](Row& row) { row.hours = always; }, ""},
        {"orders fill at the close", [](Row& row) { row.fills = Fills::at_the_close; }, beside_long_bars(share, true)},
        {"a fill calculates again", [](Row& row) { row.fills = Fills::behind_a_fill; }, beside_long_bars(share, true)},
        {"every tick calculates", [](Row& row) { row.fills = Fills::at_every_tick; }, beside_long_bars(share, true)},
    });

    Row ends;
    ends.ends = true;
    play("half hours stamped where they end", ends, {
        {"a request", [](Row&) {}, stamped_at_ends(share, "10:00", 30)},
        {"with lookahead", [](Row& row) { row.way = Way::ahead; }, stamped_at_ends(share, "10:00", 30)},
        {"a request made while the script runs", [](Row& row) { row.way = Way::made; },
         stamped_at_ends(share, "10:00", 30)},
        {"the other symbol is not read", [](Row& row) { row.way = Way::unread; }, outside(share)},
        {"stamped where they open", [](Row& row) { row.ends = false; }, ""},
        {"an hour", [](Row& row) { row.input = row.chart = "60"; row.length = 60; },
         stamped_at_ends(share, "10:30", 60)},
        {"four hours and two short days", [](Row& row) {
            row.input = row.chart = "240";
            row.length = 240;
            row.short_days = {6, 12};
        }, stamped_at_ends(share, "13:30", 240) + ',' + beside_long_bars(share)},
        {"joined into days", [](Row& row) { row.chart = "1D"; },
         stamped_at_ends(share, "10:00", 30) + ',' + beside_long_bars(share)},
        {"joined into days, a request made while the script runs", [](Row& row) {
            row.chart = "1D";
            row.way = Way::made;
        }, stamped_at_ends(share, "10:00", 30) + ',' + beside_long_bars(share)},
        {"a night", [](Row& row) { row.hours = night; }, stamped_at_ends(night, "18:30", 30)},
        {"no close between two days", [](Row& row) { row.hours = no_gap; }, stamped_at_ends(no_gap, "17:30", 30)},
        {"round the clock", [](Row& row) { row.hours = always; }, ""},
        {"three days, the first and the last one in part", [](Row& row) {
            row.days = 3;
            row.missing = 4;
        }, stamped_at_ends(share, "10:00", 30)},
        {"one of them stands at an opening", [](Row& row) { row.one_at_an_opening = true; }, outside(share)},
        {"three days of twenty close early", [](Row& row) { row.short_days = {6, 12, 17}; }, outside(share)},
        // The prices of a finer feed can show it as well, and the run has one line all the same. These files hold one
        // day: behind a pause the first finer bars would lie in no chart bar, and such a run is refused.
        {"one day with a finer feed", [](Row& row) {
            row.days = 1;
            row.finer = true;
        }, stamped_at_ends(share, "10:00", 30)},
        {"one day with a finer feed, the other symbol is not read", [](Row& row) {
            row.days = 1;
            row.finer = true;
            row.way = Way::unread;
        }, ends_by_prices(share)},
        {"one day with a finer feed, round the clock", [](Row& row) {
            row.days = 1;
            row.finer = true;
            row.hours = always;
        }, ends_by_prices(always)},
    });
    return ok ? 0 : 1;
}
