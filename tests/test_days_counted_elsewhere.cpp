#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include "../runner/json.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

// The exchange's own days can come from a file that writes only their dates by another place's clock. Its stamps can
// lie between two sessions or behind the opening of the day, and the run can count a bar for the day before or behind,
// or from its stamp on. The prices tell it: "most of the bars with one time of the day, and at least three, open at the
// first price of another trading day than the one for which the run counts them, or of the same one ahead of the stamp"
// (docs/pages/mtf.md). A run can show such a file wrong, but not in silence: it warns once with `days_cut_elsewhere`
// (docs/pages/report-schema.md). What is right is the same run with each bar stamped at its opening. Where both show
// the same on every bar, the run says nothing.
//
// The dates and the prices are made up. No two rows open at one price.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

// The zone lies five hours behind UTC. Date 0 is Monday, 1 January 2029, and the last one is a Friday.
constexpr const char* zone = "Etc/GMT+5";
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);
constexpr int dates = 68, whole_day = 1440;
constexpr Stamp at(int date, int minutes) {
    return ((first_date + date) * whole_day + minutes + 300) * Stamp{60'000};
}
constexpr int weekday(int date) { return date % 7; }  // Monday is 0

// The hours of a market, in minutes from the midnight of a day's own date. An evening before it is negative. A first
// part ends at `pause`, and a second one goes on at `again`. A night in front of the day is that first part, if it
// opens later than that: it lies on the evening of the trading date before.
struct Hours {
    const char* text;
    int opens, closes, pause = 0, again = 0;
};
constexpr Hours share{"0930-1600", 570, 960}, night{"1800-1700", -360, 1020}, no_gap{"1700-1700", -420, 1020};
constexpr Hours always{"24x7", 0, whole_day}, noon{"0900-1130,1230-1500", 540, 900, 690, 750};
constexpr Hours night_apart{"1500-0500,0900-1400:23456", 900, 840, whole_day + 300, 540};

struct Row {
    const char* name;
    Hours hours;
    int stamp;                     // of each bar on file, in minutes from the midnight of its first date
    char unit = 'D';
    bool listed = false;           // the run has the list of all trading days
    int change = 0, from = dates;  // from this date on the stamps lie so many minutes later
};

struct Data {
    std::vector<Bar> rows, file;  // each bar on file is stamped at its opening
    std::vector<int> firsts;      // the first date of each
    SessionDates listed;

    explicit Data(const Row& row) {
        const auto& hours = row.hours;
        int before = -3;  // the trading date before, a Friday
        for (int date = 0; date < dates; ++date) {
            if (hours.closes != whole_day && weekday(date) >= 5) continue;
            const auto first = rows.size();
            if (hours.pause) add(hours.opens > hours.again ? before : date, hours.opens, hours.pause);
            add(date, hours.pause ? hours.again : hours.opens, hours.closes);
            before = date;
            listed.emplace_back(rows[first].timestamp, at(date, hours.closes));
            const int its = row.unit == 'W' ? date - weekday(date) : date;
            const bool goes_on = !firsts.empty() && firsts.back() == its;
            if (!goes_on) {
                firsts.push_back(its);
                file.push_back(rows[first]);
            }
            Bar& bar = file.back();
            for (auto next = goes_on ? first : first + 1; next < rows.size(); ++next) {
                bar.high = std::max(bar.high, rows[next].high);
                bar.low = std::min(bar.low, rows[next].low);
                bar.close = rows[next].close;
                bar.volume += rows[next].volume;
            }
        }
    }

    // The same bars with the stamps that the file has.
    std::vector<Bar> stamped(const Row& row) const {
        auto out = file;
        for (std::size_t bar = 0; bar < out.size(); ++bar)
            out[bar].timestamp = at(firsts[bar], row.stamp + (firsts[bar] >= row.from ? row.change : 0));
        return out;
    }

private:
    void add(int date, int from, int until) {
        for (int minutes = from; minutes < until; minutes += 30) {
            const auto price = 100 + static_cast<double>(rows.size());
            rows.push_back({price, price + 0.75, price - 0.25, price + 0.5, 1 + static_cast<double>(rows.size() % 5),
                            at(date, minutes)});
        }
    }
};

constexpr const char* requested[]{"D", "W", "M"};
using Look = std::array<double, 2 * std::size(requested)>;

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;  // by chart bar: the close that each request shows, without lookahead and with it

    explicit Script(const Row& row) {
        set_syminfo_timezone(zone);
        set_syminfo_session(row.hours.text);
        configure_pine_strategy(source::PineStrategyConfig{});
    }

private:
    Look now_{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int id = 0; id < static_cast<int>(now_.size()); ++id)
            register_security_eval(id, std::string(requested[id / 2]), input_tf_, id % 2 != 0, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id % 2 != 0) now_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override { looks.push_back(now_); }
};

bool play(Script& script, const Row& row, const Data& data, const std::vector<Bar>& file) {
    const auto count = [](const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); };
    const bool taken = (!row.listed || script.set_symbol_calendar(data.listed))
        && script.set_native_security_feed(std::string(1, row.unit), file.data(), count(file));
    if (taken) script.run(data.rows.data(), count(data.rows), "30", "30");
    return taken && script.last_error().empty() && script.looks.size() == data.rows.size();
}

// What the run says of the file, else nothing.
std::string told_by(Script& script) {
    const auto told = live::parse_json(strategy_get_run_warnings(static_cast<BacktestEngine*>(&script)));
    std::string out;
    for (const auto& warning : told.items)
        if (warning.at("code").text() == "days_cut_elsewhere") out += warning.dump();
    return out;
}

// The words for the first bar that the run counts from `counted` on, though it opens at another time.
std::string words_for(const Row& row, const std::string& opens, const std::string& stamp, const std::string& cut_at,
                      const std::string& apart, const std::string& counted) {
    const bool days = row.unit == 'D';
    const std::string name = days ? "day" : "week";
    return R"({"args":{"cut_at":")" + cut_at + R"( UTC","hint":"These results can't be trusted. The exchange's )"
        + "file of " + name + "s stamps the " + name + " that opens at " + opens + " at " + stamp + ", " + apart
        + " that, and the run counts it from " + counted + " on. So the script could see prices too early or too late."
          " Leave the file out, and the run makes days, weeks and months of the chart's own bars. Or stamp each " + name
        + " where " + (days ? "the hours open" : "its first day opens") + ", at " + opens.substr(11) + " in " + zone
        + R"(.","session":")" + row.hours.text + R"(","timeframe":")" + std::string(1, row.unit)
        + R"("},"code":"days_cut_elsewhere"})";
}

enum class Expected { right, either };  // the run is right and says nothing, or it is wrong and warns

bool check(const Row& row, Expected expected, const std::string& words = {}) {
    const Data data(row);
    Script right(row), script(row);
    if (!play(right, row, data, data.file) || !play(script, row, data, data.stamped(row))) {
        std::cerr << "NOT COMPARED [" << row.name << "]: expected two runs to their end, got '" << right.last_error()
                  << "' and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0;
    for (std::size_t bar = 0; bar < right.looks.size(); ++bar) wrong += script.looks[bar] != right.looks[bar];
    const auto said = told_by(script), at_openings = told_by(right);
    const bool warns = expected == Expected::either && wrong;
    if (said == (warns ? words : std::string()) && at_openings.empty() && (warns || !wrong)) return true;
    std::cerr << "FAIL [" << row.name << "], wrong on " << wrong << " of " << right.looks.size()
              << " chart bars: expected " << (warns ? words : "none wrong and nothing said") << ", got "
              << (said.empty() ? "nothing" : said)
              << (at_openings.empty() ? "" : ", and with stamps at the openings ") << at_openings << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    const auto says = [&](const Row& row, Expected expected, const char* opens, const char* stamp, const char* cut_at,
                          const char* apart, const char* counted) {
        ok = check(row, expected, words_for(row, opens, stamp, cut_at, apart, counted)) && ok;
    };
    using E = Expected;
    // A stamp ahead of the session of the day before. The bar counts for that day.
    says({"a share, eight in the morning before", share, -960}, E::either,
         "2029-01-02 09:30", "2029-01-01 08:00", "13:00", "25 hours and 30 minutes ahead of", "2029-01-01 09:30");
    // The run reads the first five weeks right, which are stamped at ten.
    says({"the same behind five weeks of another time", share, -840, 'D', false, -120, 35}, E::either,
         "2029-02-06 09:30", "2029-02-05 08:00", "13:00", "25 hours and 30 minutes ahead of", "2029-02-05 09:30");
    // One behind the close. The bar counts for the next day.
    says({"a night and a day, half an hour behind the close", night_apart, 870}, E::either,
         "2028-12-29 15:00", "2029-01-01 14:30", "19:30", "71 hours and 30 minutes behind", "2029-01-01 15:00");
    says({"a break at noon, two hours behind the close", noon, 1020}, E::either,
         "2029-01-01 09:00", "2029-01-01 17:00", "22:00", "8 hours behind", "2029-01-02 09:00");
    // One inside its own session. The bar counts from there on.
    says({"round the clock", always, 300}, E::either,
         "2029-01-01 00:00", "2029-01-01 05:00", "10:00", "5 hours behind", "2029-01-01 05:00");
    says({"no close, an hour behind the opening", no_gap, -360}, E::either,
         "2029-01-01 17:00", "2029-01-01 18:00", "23:00", "1 hour behind", "2029-01-01 18:00");
    says({"weeks without a close, eight hours behind the opening", no_gap, 60, 'W'}, E::either,
         "2028-12-31 17:00", "2029-01-01 01:00", "06:00", "8 hours behind", "2029-01-01 01:00");
    // One on the day before. The run has cut the days of the list there.
    says({"no close, the days are listed, eleven in the morning before", no_gap, -780, 'D', true}, E::either,
         "2029-01-02 17:00", "2029-01-02 11:00", "16:00", "6 hours ahead of", "2029-01-02 11:00");

    // The run reads these right.
    for (const Row& row : {Row{"a share at midnight UTC", share, -300},
                           Row{"a share, an hour behind midnight", share, 60},
                           Row{"a share, eleven in the morning before", share, -780},
                           Row{"a night, an hour ahead of midnight", night, -60},
                           Row{"a night, an hour behind midnight", night, 60}, Row{"no close, at midnight", no_gap, 0},
                           Row{"no close, eleven in the morning before", no_gap, -780},
                           Row{"a night and a day, eight in the morning", night_apart, 480}})
        ok = check(row, E::right) && ok;
    return ok ? 0 : 1;
}
