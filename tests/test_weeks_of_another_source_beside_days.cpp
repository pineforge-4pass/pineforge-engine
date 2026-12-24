#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

// Weeks and months on file can be cut some hours behind the opening of their first session. "Each of them then goes on
// into the next session, and most neither open at the price of their first day nor close at that of their last one"
// (docs/pages/mtf.md), and on a chart of days each comes with the day in which it ends. In a file from another source
// no bar has such a price either. But where its stamps only write a date, each bar holds the days of its own week or
// month and comes with the last of them. Such bars came a day late if the market opens at the price of its last close
// and the prices on file always lie a little higher. Where the chart's days themselves are cut at midnight, a month
// whose last date is a Sunday ends with that date's short day in the evening, and it comes with that one. A file can
// also be made of such days and count a Sunday's with the Monday behind it. From another source these months came a day
// late, too.
//
// The prices are made up. An hour opens where the one before has closed, but for one in eight, and it closes up to 0.90
// from there. The file is stamped at midnight UTC, an hour or two behind the opening of a day, or beside such days at
// the exchange's midnight. What is right is the file's own bar: the last one that is over with the chart bar.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, day_ms = 24 * hour;
constexpr int behind_utc = 5;  // the exchange's clock, in hours
constexpr Stamp first_date = native_calendar::native_civil_days(2029, 1, 1);  // a Monday

struct Market {
    const char *hours, *type;
    int opens, closes;                 // in hours from the midnight of a day's own date
    int night_ends = 0, goes_on = 0;   // of a night apart from the day
};
constexpr Market markets[]{{"1800-1700", "futures", -6, 17}, {"1700-1700", "forex", -7, 17}};
constexpr Market night_apart{"1900-0700,0900-1300:23456", "futures", -5, 13, 7, 9};
constexpr Market night_of_any_day{"1900-0700,0900-1300", "futures", -5, 13, 7, 9};
// Those of the chart's rows, all of them 0.02 higher, or each one 0.01 to 0.03 above or below its own.
enum class Prices { rows, higher, around };

struct Scene {
    const Market& market;
    char unit;
    Prices prices;
    bool cut;  // each bar lasts from its stamp to the next one, else it has the days of its own week or month
    int dates;
    std::uint32_t seed;
    bool cut_days = false;  // the chart's days last from midnight to midnight by the exchange's clock, as on file
    bool made_of_days = false;  // and a Sunday's short one counts with the Monday behind it
};

struct Numbers {
    std::uint32_t state;
    int below(int bound) {
        state = state * 1664525u + 1013904223u;
        return static_cast<int>((state >> 16) % static_cast<std::uint32_t>(bound));
    }
};

// Prices in hundredths, as the hours make them.
struct Made {
    Stamp stamp;
    int open, high, low, close;
    std::size_t last_day;  // the last chart bar of which it has an hour

    void join(const Made& next) {
        high = std::max(high, next.high);
        low = std::min(low, next.low);
        close = next.close;
        last_day = next.last_day;
    }
    Bar bar() const { return {open / 100.0, high / 100.0, low / 100.0, close / 100.0, 1, stamp}; }
};

// The first date of the week or the month that holds a date.
Stamp first_of(char unit, Stamp date) {
    return unit == 'W' ? date - (date - first_date + 7) % 7 : date - native_calendar::native_civil_date(date).day + 1;
}

struct Data {
    std::vector<Bar> days;
    std::vector<Made> file;

    explicit Data(const Scene& scene) {
        const auto& market = scene.market;
        const Stamp midnight = scene.cut_days ? behind_utc * hour : 0;
        Numbers numbers{scene.seed};
        std::vector<Made> rows;
        std::optional<Stamp> of_row, of_bar;  // the date of the last row, and the first one of the last bar on file
        int last = 100'000;
        for (Stamp date = first_date; date < first_date + scene.dates; ++date) {
            if ((date - first_date) % 7 > 4) continue;
            for (int at = market.opens; at < market.closes; ++at) {
                if (market.night_ends && market.night_ends <= at && at < market.goes_on) continue;
                const Stamp opens = date * day_ms + (at + behind_utc) * hour;
                const int open = last + (numbers.below(8) ? 0 : numbers.below(121) - 60);
                last = open + numbers.below(181) - 90;
                Made one{opens, open, std::max(open, last) + numbers.below(21),
                         std::min(open, last) - numbers.below(21), last, rows.size()};
                const Stamp by_clock = (opens - midnight) / day_ms, its = scene.cut_days ? by_clock : date;
                if (of_row == its) {
                    one.last_day = rows.size() - 1;
                    rows.back().join(one);
                } else {
                    of_row = its;
                    rows.push_back(one);
                    if (scene.cut_days) rows.back().stamp = its * day_ms + midnight;
                }
                const bool goes_on = scene.made_of_days && (by_clock - first_date + 7) % 7 == 6;
                const auto first = first_of(scene.unit, scene.cut ? by_clock + goes_on : date);
                if (of_bar == first) {
                    file.back().join(one);
                    continue;
                }
                of_bar = first;
                file.push_back(one);
                file.back().stamp = first * day_ms + midnight;
            }
        }
        for (const Made& row : rows) days.push_back(row.bar());
        const auto away = [&] {
            if (scene.prices != Prices::around) return scene.prices == Prices::higher ? 2 : 0;
            const int most = 1 + numbers.below(3);
            return numbers.below(2) ? most : -most;
        };
        for (Made& bar : file) {
            bar.open += away();
            bar.close += away();
            bar.high = std::max({bar.high + away(), bar.open, bar.close});
            bar.low = std::min({bar.low + away(), bar.open, bar.close});
        }
    }
};

struct Script final : source::PineStrategyHost {
    std::vector<Bar> shown;  // by chart bar: the last week or month that is over

    explicit Script(const Scene& scene) : unit_(1, scene.unit) {
        set_syminfo_type(scene.market.type);
        set_syminfo_timezone("Etc/GMT+5");
        set_syminfo_session(scene.market.hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, unit_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) now_ = bar;
    }
    void on_source_bar(const Bar&) override { shown.push_back(now_); }

    const std::string unit_;
    Bar now_{};
};

bool check(const Scene& scene) {
    const Data data(scene);
    std::vector<Bar> file;
    for (const Made& one : data.file) file.push_back(one.bar());
    const auto count = [](const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); };
    const std::string name = std::string("[") + scene.market.hours + ", \"" + scene.unit + "\" "
        + (scene.made_of_days ? "made of days that are cut" : scene.cut ? "cut" : "with the date")
        + (scene.made_of_days ? " at midnight, " : scene.cut_days ? " at midnight as the days, " : " at midnight UTC, ")
        + (scene.prices == Prices::rows ? "the rows' prices" : scene.prices == Prices::higher ? "prices 0.02 higher"
                                                                                              : "prices around them")
        + ", " + std::to_string(scene.dates) + " dates, numbers from " + std::to_string(scene.seed) + "]";
    Script script(scene);
    if (script.set_native_security_feed(std::string(1, scene.unit), file.data(), count(file)))
        script.run(data.days.data(), count(data.days), "1D", "1D");
    if (!script.last_error().empty() || script.shown.size() != data.days.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << data.days.size() << " chart bars, got "
                  << script.shown.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0;
    // Nothing tells whether the bar goes on with which the data end.
    for (std::size_t day = 0; day + 1 < data.days.size(); ++day) {
        const Made* over = nullptr;
        for (const Made& one : data.file)
            if (one.last_day <= day) over = &one;
        if (!over || (scene.cut && over == data.file.data())) continue;  // the data begin inside the first one
        const Bar right = over->bar(), &got = script.shown[day];
        if ((got.open == right.open && got.high == right.high && got.low == right.low && got.close == right.close)
            || wrong++) continue;
        std::cerr << "FAIL " << name << " on chart bar " << day + 1 << ": expected the bar that opens at " << right.open
                  << " and closes at " << right.close << ", got " << got.open << " and " << got.close;
    }
    if (wrong) std::cerr << "; wrong on " << wrong << " of " << data.days.size() - 1 << " chart bars\n";
    return !wrong;
}

// The stamps cut the two Mondays of two weeks. So the first week shows that its prices are another source's only where
// its highest or its lowest day is one of those in between.
bool shows_source(const Scene& scene) {
    const auto days = Data(scene).days;
    const auto between = [&](auto day) { return day != days.begin() && day != days.begin() + 5; };
    return between(std::max_element(days.begin(), days.begin() + 6,
                                    [](const Bar& one, const Bar& other) { return one.high < other.high; }))
        || between(std::min_element(days.begin(), days.begin() + 6,
                                    [](const Bar& one, const Bar& other) { return one.low < other.low; }));
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets) {
        for (const char unit : {'W', 'M'})
            for (const Prices prices : {Prices::rows, Prices::higher, Prices::around})
                for (const bool cut : {false, true})
                    for (std::uint32_t seed = 1; seed <= 5; ++seed)
                        ok &= check({market, unit, prices, cut, 370, seed});
        // Two weeks, so only one pair of bars. The rows' own prices tell a cut there, too, and others prove nothing.
        for (std::uint32_t seed = 1; seed <= 20; ++seed) {
            for (const bool cut : {false, true}) ok &= check({market, 'W', Prices::rows, cut, 12, seed});
            for (const Prices prices : {Prices::higher, Prices::around}) {
                const Scene scene{market, 'W', prices, false, 12, seed};
                if (shows_source(scene)) ok &= check(scene);
            }
        }
    }
    // The last date of September is a Sunday.
    for (std::uint32_t seed = 1; seed <= 5; ++seed)
        ok &= check({night_apart, 'M', Prices::rows, true, 370, seed, true});
    // October begins on a Monday. So the Sunday in front of it shows on which side its short day lies.
    for (const Market& market : {night_apart, night_of_any_day})
        for (const Prices prices : {Prices::higher, Prices::around})
            for (std::uint32_t seed = 1; seed <= 5; ++seed)
                ok &= check({market, 'M', prices, true, 370, seed, true, true});
    return ok ? 0 : 1;
}
