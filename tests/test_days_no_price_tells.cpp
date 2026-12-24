#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// The exchange's own days, weeks or months can come from another source, and their prices aren't those of the run's
// rows then. If its stamps don't lie where the hours open either, nothing tells which rows a bar holds: those of the
// date that the run gives it, those from its stamp to the next one, or those of the next date. The run goes on, and a
// request could show a bar before its last price was there. Of such a file the run warns once, `days_cut_elsewhere`
// (docs/pages/mtf.md). A run said nothing in the first group of scenes before.
//
// The dates, the hours and the prices are made up. No two rows open at one price, and none closes at one. A price of
// the other source lies hundreds of rows away from its own, each by another distance, and it equals none of them.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;  // in minutes by UTC, or a date

constexpr Stamp whole_day = 1440;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2029, month, day); }
constexpr Stamp first_date = on(1, 1), last_date = on(3, 9);  // a Monday and a Friday
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0

struct Market {
    const char *hours, *zone;
    int ahead_of_utc, opens, closes;  // in minutes from the midnight of a date, before it for the evening ahead
    bool weekends = false;
    int again = 0;  // here a day part opens behind a night, from the evening of the trading date before until five
};
constexpr Market share{"0930-1600", "Etc/GMT+5", -300, 570, 960};
constexpr Market extended{"0400-2000", "Etc/GMT+5", -300, 240, 1200};
constexpr Market long_day{"0800-2200", "Etc/GMT-1", 60, 480, 1320};
constexpr Market night{"1800-1700", "Etc/GMT+5", -300, -360, 1020};
constexpr Market night_apart{"1500-0500,0845-1345:23456", "Etc/GMT-8", 480, 900, 825, false, 525};
constexpr Market no_close{"1700-1700", "Etc/GMT+5", -300, -420, 1020}, always{"24x7", "UTC", 0, 0, 1440, true};

struct File {
    // Each stamp lies so many minutes behind the midnight of its date by UTC, or ahead of it. Or where the date opens.
    std::optional<int> stamp;
    bool cuts = false;  // its days last from one such time to the next one, and else they are the market's own
    bool own_prices = false, own_volumes = false;  // those of the rows
    int from = 0, until = 0;  // of each date only the rows between these minutes, if they are given
};

struct Scene {
    const char* name;
    Market market;
    File file;
    char unit = 'D';
    bool listed = false;  // the run has the list of all trading days
    bool made = false;    // the script asks while it runs
    bool early = false;   // two dates open at 15:00 on the day before, and the days ahead of them end at 14:00
    const char* regular = "";   // the regular hours, if the run is told them
    Stamp from = 0, until = 0;  // the run has only the rows between these two times, if they are given
};

struct Data {
    std::vector<Bar> rows, file;
    SessionDates listed;

    explicit Data(const Scene& scene) : scene_(scene) {
        const auto& market = scene.market;
        Stamp before = first_date - 3;  // the trading date before, a Friday
        for (Stamp date = first_date; date <= last_date; ++date) {
            if (!market.weekends && weekday(date) >= 5) continue;
            const auto opens_early = [&](Stamp one) { return scene.early && (one == on(1, 17) || one == on(1, 18)); };
            const Stamp opens = market.again ? (before - date) * whole_day + market.opens
                : opens_early(date) ? -540 : market.opens;
            const Stamp closes = opens_early(date) || opens_early(date + 1) ? 840 : market.closes;
            add(date, opens, market.again ? (before + 1 - date) * whole_day + 300 : closes);
            if (market.again) add(date, market.again, closes);
            listed.emplace_back(instant(date, opens), instant(date, closes));
            before = date;
        }
        if (!scene.file.own_prices) take_other_prices();
        if (!scene.until) return;
        const auto out = std::remove_if(rows.begin(), rows.end(), [&](const Bar& row) {
            return row.timestamp < scene.from * 60'000 || scene.until * 60'000 <= row.timestamp;
        });
        rows.erase(out, rows.end());
    }

private:
    const Scene& scene_;
    std::optional<Stamp> held_;  // the first date of the last bar on file

    Stamp instant(Stamp date, Stamp minutes) const {
        return (date * whole_day + minutes - scene_.market.ahead_of_utc) * 60'000;
    }
    // The first date of the day, the week or the month that holds a date.
    Stamp first_of(Stamp date) const {
        if (scene_.unit == 'W') return date - weekday(date);
        return scene_.unit == 'M' ? date - native_calendar::native_civil_date(date).day + 1 : date;
    }
    void add(Stamp date, Stamp from, Stamp until) {
        const auto& file_as = scene_.file;
        for (Stamp minutes = from; minutes < until; minutes += 30) {
            const auto number = 10'000 + static_cast<double>(rows.size());
            const double volume = 1 + static_cast<double>(rows.size() % 5);
            const Bar row{number + 0.25, number + 2, number, number + 1, volume, instant(date, minutes)};
            rows.push_back(row);
            if (file_as.until && (minutes < file_as.from || file_as.until <= minutes)) continue;
            const auto cut_at = file_as.stamp.value_or(0);
            const auto first = first_of(file_as.cuts ? (row.timestamp / 60'000 - cut_at) / whole_day : date);
            if (held_ != first) {
                held_ = first;
                file.push_back(row);
                if (file_as.stamp) file.back().timestamp = (first * whole_day + cut_at) * 60'000;
                if (!file_as.own_volumes) file.back().volume = 0;
                continue;
            }
            Bar& bar = file.back();
            bar.high = std::max(bar.high, row.high);
            bar.low = std::min(bar.low, row.low);
            bar.close = row.close;
            if (file_as.own_volumes) bar.volume += row.volume;
        }
    }
    void take_other_prices() {
        constexpr std::array<double, 7> away{310.1, -430.3, 570.7, -290.9, 610.1, -770.7, 130.3};
        std::size_t asked = 0;
        const auto next = [&] { return away[asked++ % away.size()]; };
        for (Bar& bar : file) {
            bar.open += next();
            bar.close += next();
            bar.high = std::max({bar.high + next(), bar.open, bar.close});
            bar.low = std::min({bar.low + next(), bar.open, bar.close});
        }
    }
};

struct Script final : source::PineStrategyHost {
    int calculated = 0;

    explicit Script(const Scene& scene) : scene_(scene) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone(scene.market.zone);
        set_syminfo_session(scene.market.hours);
        if (*scene.regular) set_syminfo_string("regular_hours", scene.regular);
    }

private:
    const Scene& scene_;
    std::optional<source::PineRuntimeSecurityCursor> cursor_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int number = 0;
        if (scene_.made)
            register_security_eval(number, std::string("240"), input_tf_, false, false);
        else
            for (const char* timeframe : {"D", "W", "M"})
                register_security_eval(number++, std::string(timeframe), input_tf_, false, false);
    }
    void evaluate_security(int, const Bar&, bool) override {}
    void on_source_bar(const Bar& bar) override {
        const auto number = static_cast<std::uint64_t>(calculated++);
        if (!scene_.made) return;
        if (!cursor_)
            cursor_.emplace(make_runtime_security_cursor(std::string(1, scene_.unit), false, false, false, false));
        cursor_->feed({bar, number, number + 1}, [](const Bar&, bool) {}, [] {});
    }
};

// What the run says about the file, else nothing.
std::string told_by(Script& script) {
    const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    std::string out;
    for (const auto& warning : told.items)
        if (warning.at("code").text() == "days_cut_elsewhere") out += warning.dump();
    return out;
}

// `opens`: where the hours open. `read_as`: the rows that the run gives a bar.
std::string words_for(const Scene& scene, const std::string& cut_at, const std::string& opens,
                      const std::string& read_as) {
    const bool days = scene.unit == 'D', weeks = scene.unit == 'W';
    const std::string name = days ? "day" : weeks ? "week" : "month";
    const std::string there = days ? "the hours open" : "its first day opens";
    return R"({"args":{"cut_at":")" + cut_at + R"(","hint":"These results may be wrong. The exchange's file of )" + name
        + "s stamps each " + name + " at " + cut_at + ", not where " + there + ", and no price or volume in it shows"
          " which hours such a " + name + " holds, as in a file from another source. The run reads it as the " + read_as
        + ". If that is right, so are the results. If not, the script could see prices up to "
        + (days ? "24 hours" : weeks ? "7 days" : "a month") + " too early. Leave the file out, and the run makes days,"
          " weeks and months of the chart's own bars. Or cut and stamp each " + name + " where " + there + ", at "
        + opens + " in " + scene.market.zone + R"(.","session":")" + scene.market.hours + R"(","timeframe":")"
        + scene.unit + R"("},"code":"days_cut_elsewhere"})";
}

bool check(const Scene& scene, const std::string& expected = {}) {
    const Data data(scene);
    Script script(scene);
    const auto count = [](const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); };
    const bool taken = (!scene.listed || script.set_symbol_calendar(data.listed))
        && script.set_native_security_feed(std::string(1, scene.unit), data.file.data(), count(data.file));
    if (taken) script.run(data.rows.data(), count(data.rows), "30", "30");
    if (!taken || !script.last_error().empty() || script.calculated == 0) {
        std::cerr << "NOT COMPARED [" << scene.name << "]: expected a run to its end, got " << script.calculated
                  << " calculations and '" << script.last_error() << "'\n";
        return false;
    }
    const auto said = told_by(script);
    if (said == expected) return true;
    std::cerr << "FAIL [" << scene.name << "]: expected " << (expected.empty() ? "nothing" : expected) << ", got "
              << (said.empty() ? "nothing" : said) << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    const auto warns = [&](const Scene& scene, const char* cut_at, const char* opens, const char* read_as) {
        ok = check(scene, words_for(scene, cut_at, opens, read_as)) && ok;
    };
    const auto file = [](std::optional<int> stamp, bool cuts, bool own_prices = false, bool own_volumes = false) {
        File out;
        out.stamp = stamp;
        out.cuts = cuts;
        out.own_prices = own_prices;
        out.own_volumes = own_volumes;
        return out;
    };
    const auto with = [](Scene scene, const auto& change) {
        change(scene);
        return scene;
    };
    const char* const by_date = "trading day of that stamp";
    const char* const by_stamps = "hours from that stamp to the next one";

    // A midnight inside a date can cut the file there, or it only writes a date.
    warns({"a night and a day in one, cut at 16:00 UTC", night, file(-480, true)}, "16:00 UTC", "18:00", by_date);
    warns({"a night apart from the day, cut at midnight UTC in the pause between them", night_apart, file(0, true)},
          "00:00 UTC", "15:00", by_date);
    warns({"no close, cut at midnight UTC", no_close, file(0, true)}, "00:00 UTC", "17:00", by_date);
    warns(with({"round the clock, stamped at 16:00 UTC, the days are listed", always, file(-480, false)},
               [](Scene& scene) { scene.listed = true; }), "16:00 UTC", "00:00", by_date);
    // Here the run cuts the days where the file does, and it could hold whole days all the same.
    warns({"no close, cut at 16:00 UTC", no_close, file(-480, true)}, "16:00 UTC", "17:00", by_stamps);
    // Ahead of the opening, at the midnight of a place eleven hours ahead of UTC, where the next date begins.
    warns({"a share, the next date from the far east", share, file(-660, false)}, "13:00 UTC", "09:30", by_date);
    warns({"weeks cut at midnight UTC", night, file(0, true), 'W'}, "00:00 UTC", "18:00", "week of that stamp");
    // Three of them, and none is stamped at an opening.
    warns({"months dated at midnight UTC", night, file(0, false), 'M'}, "00:00 UTC", "18:00", "month of that stamp");
    warns(with({"asked for while the script runs", night, file(-480, true)}, [](Scene& scene) { scene.made = true; }),
          "16:00 UTC", "18:00", by_date);

    const std::vector<Scene> silent{
        // The rows' own prices or volumes tell it.
        {"cut at 16:00 UTC, the rows' prices", night, file(-480, true, true)},
        {"the exchange's midnight, the rows' prices", night, file(300, false, true)},
        {"the exchange's midnight, the rows' volumes", night, file(300, false, false, true)},
        with({"the day part alone, the rows' prices", night_apart, file(-480, false, true)}, [](Scene& scene) {
            scene.file.from = 525;
            scene.file.until = 825;
        }),
        with({"the regular hours alone from nine on, the rows' prices", long_day, file(480, false, true)},
             [](Scene& scene) {
                 scene.file.from = 540;
                 scene.file.until = 1050;
             }),
        // Neither its opening nor its close is one of the trading day here, and the stamp lies inside that.
        with({"the regular hours of a share, dated at 16:00 UTC, the rows' prices", extended, file(960, false, true)},
             [](Scene& scene) {
                 scene.file.from = 570;
                 scene.file.until = 960;
             }),
        with({"two months, the next one from 16:00 UTC, the rows' prices", share, file(-480, false, true), 'M'},
             [](Scene& scene) { scene.from = on(1, 1) * whole_day, scene.until = on(2, 20) * whole_day; }),
        // The data begin and end inside one day, so its first price and its last one aren't known.
        with({"a part of one day, the rows' prices", night, file(300, false, true)}, [](Scene& scene) {
            scene.from = on(1, 3) * whole_day + 60;
            scene.until = on(1, 3) * whole_day + 900;
        }),
        // From here on the prices are another source's. Each of these stamps stands for one day alone.
        {"a share at its own midnight", share, file(300, false)},
        {"a share at midnight UTC", share, file(0, false)},
        {"a night at its openings", night, file(std::nullopt, false)},
        // Of two stamps among many openings nothing follows for the file.
        with({"a night at its openings, two of them early", night, file(std::nullopt, false)},
             [](Scene& scene) { scene.early = true; }),
        // It has bars on Fridays, and no place dates them for a Saturday.
        {"a share, 13:00 UTC on each date", share, file(780, false)},
        {"a share with early and late trading, half past nine", extended, file(870, false)},
        with({"a longer day, stamped where the regular hours open", long_day, file(480, false)},
             [](Scene& scene) { scene.regular = "0900-1730"; }),
        // Bars on Sundays and none on Fridays: the run counts each of them for the next date.
        {"a share, the next date from 16:00 UTC", share, file(-480, false)},
    };
    for (const Scene& scene : silent) ok = check(scene) && ok;
    return ok ? 0 : 1;
}
