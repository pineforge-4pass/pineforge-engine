#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// The hours that a script writes into time() and time_close(). TradingView reads them so: each part belongs to the
// date on which it ends by its own spelling, and the order of the parts doesn't matter. 2200-0400 ends on the date
// behind its evening. 1600-0000 and 1600-2400 end with the date on which they begin, and 1600-2800 still belongs to it
// at four in the next morning. So a night in one piece and the same night in two are different days.
//
// A day opens with the first of its parts and ends with the last one, and a bar of an hour counts from the opening of
// its part: outside of them time() is na. A week opens with its first day and lasts up to the opening of the next one,
// so it holds every bar. Several parts trade from Monday to Friday, also if no weekdays are named, and a single part
// without weekdays on every date. Such hours know no day off. The hours and the dates are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
using Times = std::pair<Stamp, Stamp>;  // when a bar opens and when it closes

constexpr Stamp minute = 60'000, a_day = 1440 * minute, step = 30 * minute;
constexpr Stamp january = native_calendar::native_civil_days(2001, 1, 1);  // a Monday, in UTC
constexpr int day_off = 10;                                               // a Wednesday without bars

struct Part {
    int from, to;  // in minutes of the date to which it belongs
};
struct Hours {
    std::vector<std::string> texts;  // the same parts in several orders and spellings
    std::vector<Part> parts;
};

const Part night{-2 * 60, 4 * 60}, early{0, 4 * 60}, morning{8 * 60 + 30, 12 * 60 + 30}, evening{16 * 60, 21 * 60};
const Part to_midnight{16 * 60, 24 * 60}, over_midnight{16 * 60, 28 * 60}, whole_night{-8 * 60, 4 * 60};

const std::vector<Hours> all{
    {{"2200-0400,0830-1230,1600-2100", "1600-2100,2200-0400,0830-1230", "0830-1230,1600-2100,2200-0400",
      "0830-1230,2200-0400,1600-2100"}, {night, morning, evening}},
    {{"0830-1230,1600-2100", "1600-2100,0830-1230"}, {morning, evening}},
    {{"0000-0400,0830-1230,1600-0000", "0830-1230,1600-0000,0000-0400", "1600-2400,0000-0400,0830-1230"},
     {early, morning, to_midnight}},
    {{"1600-0000", "1600-2400"}, {to_midnight}},
    {{"0830-1230,1600-2800", "1600-2800,0830-1230"}, {morning, over_midnight}},
    {{"1600-0400,0830-1230", "0830-1230,1600-0400"}, {whole_night, morning}},
};

constexpr Stamp nothing = -1;

// The bar that holds a moment, by the words above alone.
Times right(const Hours& hours, bool every_day, const std::string& unit, Stamp now) {
    const auto by_from = [](const Part& a, const Part& b) { return a.from < b.from; };
    const auto by_to = [](const Part& a, const Part& b) { return a.to < b.to; };
    const auto [first, unused] = std::minmax_element(hours.parts.begin(), hours.parts.end(), by_from);
    const auto last = std::max_element(hours.parts.begin(), hours.parts.end(), by_to);
    const auto weekday = [](Stamp date) { return (date - january + 700) % 7; };  // Monday is 0
    const auto trades = [&](Stamp date) { return every_day || weekday(date) < 5; };
    const auto opens = [&](Stamp date) { return date * a_day + first->from * minute; };

    if (unit == "60") {
        for (auto date = now / a_day - 1; date <= now / a_day + 1; ++date)
            for (const auto& part : hours.parts) {
                const auto from = date * a_day + part.from * minute, to = date * a_day + part.to * minute;
                if (!trades(date) || now < from || to <= now) continue;
                const auto open = from + (now - from) / (60 * minute) * (60 * minute);
                return {open, std::min(open + 60 * minute, to)};
            }
        return {nothing, nothing};
    }
    auto date = now / a_day + 1;
    while (!trades(date) || now < opens(date)) --date;
    if (unit == "W") return {opens(date - weekday(date)), opens(date - weekday(date) + 7)};
    const auto closes = date * a_day + last->to * minute;
    return now < closes ? Times{opens(date), closes} : Times{nothing, nothing};
}

std::string when(Stamp ms) {
    if (ms == nothing) return "na";
    const auto minutes = ms / minute - january * 1440;
    return std::to_string(minutes / 1440 + 1) + " January "
        + std::to_string(10000 + minutes % 1440 / 60 * 100 + minutes % 60).substr(1);
}

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::string> wrong;  // the first difference of each text and timeframe
    std::size_t bars = 0;

    Script() {
        set_syminfo_type("crypto");
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

private:
    void on_source_bar(const Bar& bar) override {
        ++bars;
        std::size_t place = 0;
        for (const auto& hours : all)
            for (const auto& text : hours.texts)
                for (const std::string days : {"", ":23456"})
                    for (const std::string unit : {"D", "W", "60"}) {
                        if (told_.size() == place) told_.push_back(false);
                        const auto want = right(hours, days.empty() && hours.parts.size() == 1, unit, bar.timestamp);
                        const auto ask = [&](auto reads) {
                            const auto got = reads(bar.timestamp, unit, text + days, "", session_timeframe(),
                                                   syminfo_.timezone, syminfo_.session);
                            return is_na(got) ? nothing : got;
                        };
                        const Times got{ask([](const auto&... of) { return pineforge::pine_time(of...); }),
                                        ask([](const auto&... of) { return pineforge::pine_time_close(of...); })};
                        if (got != want && !told_[place]) {
                            told_[place] = true;
                            wrong.push_back("\"" + unit + "\" of " + text + days + " on the bar of "
                                            + when(bar.timestamp) + ": expected " + when(want.first) + " to "
                                            + when(want.second) + ", got " + when(got.first) + " to "
                                            + when(got.second));
                        }
                        ++place;
                    }
    }

    std::vector<bool> told_;
};
}  // namespace

int main() {
    std::vector<Bar> rows;
    for (Stamp time = january * a_day; time < (january + 17) * a_day; time += step)
        if (time / a_day != january + day_off - 1) rows.push_back({100, 100, 100, 100, 1, time});

    Script script;
    script.add_session_holiday(20010100 + day_off);
    script.run(rows.data(), static_cast<int>(rows.size()), "30", "30");
    if (!script.last_error().empty() || script.bars != rows.size()) {
        std::cerr << "NOT COMPARED: the run stops behind " << script.bars << " bars with '" << script.last_error()
                  << "'\n";
        return 1;
    }
    for (const auto& one : script.wrong) std::cerr << "FAIL " << one << '\n';
    return script.wrong.empty() ? 0 : 1;
}
