#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Hours can have several entries, each for some of the weekdays, such as "0900-1200:3456|0900-1300:2". Their trading
// days are no others than those by one entry: a date can have hours of its own, the list of all trading days can name
// one more, and a Monday can open on its Saturday. A chart of days that a run joins from hourly bars shows it: it has
// one bar for each day, which opens and closes with it. The dates and prices are made up.
//
// Source of every expected value: docs/pages/timeframes.md, "Holidays and dates with hours of their own": "A date with
// hours of its own is a trading date with exactly these hours, also when it is listed as off. Trading on any other date
// that is off belongs to the next trading date", and where hours of its own begin with a holiday's "a chart of days has
// one bar for both".

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr Stamp january = native_calendar::native_civil_days(2001, 1, 1);  // a Monday, in UTC

constexpr Stamp at(int date, int clock) { return ((january + date - 1) * 24 + clock) * hour; }

// On this date it trades from the one hour up to the other.
struct Part {
    int date, from, to;
};
using Day = std::vector<Part>;

struct Scene {
    const char* name;
    const char* hours;      // with several entries
    const char* one_entry;  // the same ones, where a single entry can say them
    std::vector<Day> days;
    int own = 0;  // the date with hours of its own, and which
    const char* its_hours = "";
    int off = 0;          // a date that the run lists as a day off
    bool listed = false;  // the run has the list of all trading days
};

constexpr char by_weekday[] = "0900-1200:3456|0900-1200:2", in_one[] = "0900-1200:23456";
const std::vector<Day> beside_a_saturday{{{12, 9, 12}}, {{13, 9, 11}}, {{15, 9, 12}}};

const std::vector<Scene> scenes{
    {"a Tuesday that opens late", by_weekday, in_one,
     {{{8, 9, 12}}, {{9, 10, 12}}, {{10, 9, 12}}}, 9, "1000-1200"},
    {"a Monday that begins with a Friday off", by_weekday, in_one,
     {{{11, 9, 12}}, {{12, 10, 12}, {15, 9, 12}}, {{16, 9, 12}}}, 15, "1000F3-1200F3,0900-1200", 12},
    {"a Monday that opens late behind a Friday off that trades", by_weekday, in_one,
     {{{11, 9, 12}}, {{12, 9, 12}, {15, 10, 12}}, {{16, 9, 12}}}, 15, "1000-1200", 12},
    {"a Saturday with hours of its own",by_weekday, in_one, beside_a_saturday, 13, "0900-1100"},
    {"a Saturday on the list of all trading days", by_weekday, in_one, beside_a_saturday, 0, "", 0, true},
    {"a Monday that opens on its Saturday", "0900-1200:3456|1000F2-1300F2,0900-1200:2", nullptr,
     {{{12, 9, 12}}, {{13, 10, 13}, {15, 9, 12}}, {{16, 9, 12}}}},
};

// Of each bar of a chart: when it opens and when it closes, its first and its last row.
using Table = std::vector<std::vector<Stamp>>;

class Script final : public source::PineStrategyHost {
public:
    Table bars;

    explicit Script(const char* hours) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }

private:
    void on_source_bar(const Bar& bar) override {
        bars.push_back({bar.timestamp, time_close(), static_cast<Stamp>(bar.open), static_cast<Stamp>(bar.close)});
    }
};

int listed(int date) { return 20010100 + date; }

std::string when(Stamp ms) {
    if (is_na(ms)) return "na";
    const auto hours = ms / hour - january * 24;
    return std::to_string(hours / 24 + 1) + " January " + std::to_string(hours % 24) + ":00";
}

std::string written(const Table& bars) {
    std::string text;
    for (const auto& bar : bars)
        text += (text.empty() ? "" : "; ") + when(bar[0]) + " to " + when(bar[1]) + " with rows "
            + std::to_string(bar[2]) + " to " + std::to_string(bar[3]);
    return text.empty() ? "no bar" : text;
}

bool check(const Scene& scene) {
    std::vector<Bar> rows;
    Table want;
    SessionDates::Values list;
    for (const auto& day : scene.days) {
        const auto first = static_cast<Stamp>(rows.size()) + 1;
        for (const auto& part : day)
            for (int clock = part.from; clock < part.to; ++clock) {
                const auto price = static_cast<double>(rows.size() + 1);  // its number
                rows.push_back({price, price, price, price, 1, at(part.date, clock)});
            }
        const auto opens = at(day.front().date, day.front().from), closes = at(day.back().date, day.back().to);
        want.push_back({opens, closes, first, static_cast<Stamp>(rows.size())});
        if (scene.listed) list.emplace_back(opens, closes);
    }

    bool ok = true;
    for (const char* const hours : {scene.hours, scene.one_entry}) {
        if (!hours) continue;
        Script script(hours);
        const bool told = (!scene.listed || script.set_symbol_calendar(SessionDates(list)))
            && (!scene.own || script.add_session_correction(listed(scene.own), scene.its_hours))
            && (!scene.off || script.add_session_holiday(listed(scene.off)));
        if (told) script.run(rows.data(), static_cast<int>(rows.size()), "60", "D");
        if (told && script.last_error().empty() && script.bars == want) continue;
        ok = false;
        std::cerr << "FAIL " << scene.name << ", by " << hours << ": expected " << written(want) << "; got "
                  << written(script.bars) << (told ? "" : ", for the run doesn't take what it is told") << ' '
                  << script.last_error() << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    int failures = 0;
    for (const auto& scene : scenes) failures += check(scene) ? 0 : 1;
    if (failures) std::cerr << failures << " of " << scenes.size() << " scenes fail\n";
    return failures ? 1 : 0;
}
