#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A file of another symbol's hours can come without closes. "Each bar's close is its open plus the timeframe"
// (docker/README.md) then, and a share's last hour, stamped at 15:30, ended at 16:30. "On each chart bar the site sees
// the last bar of the other symbol that has closed by the chart bar's close" (docs/pages/mtf.md), so a chart of days or
// weeks that closes at 16:00 showed the hour before it, on every bar.
//
// "A bar within the day ends with that symbol's hours, too, if it opens where they begin one" (the same page): the last
// one of a day, on a short day that is told as well, and one in front of a break. So it is too where the next bar opens
// at the very end that the length gives, as behind a pause of one hour. A bar whose close the file gives keeps it. Round
// the clock nothing is cut, and a missing hour changes nothing. An array of these bars has the short one in the chart
// bar in which it ends.
//
// The dates and the prices are made up: the k-th bar of the other symbol trades at k.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp monday = native_calendar::native_civil_days(2030, 1, 7);
constexpr int days = 12, short_day = 8;  // from that Monday on; the Tuesday behind it closes early
constexpr const char* short_date = "20300115";

struct Hours {
    const char *text, *on_the_short_day;
    std::vector<std::pair<int, int>> windows;  // in minutes of the date
    int closes_early;

    bool all_day() const { return windows.front().second == 1440; }
    // When this date trades.
    std::vector<std::pair<int, int>> of(int date) const {
        if (date % 7 > 4 && !all_day()) return {};
        auto its = windows;
        while (date == short_day && closes_early <= its.back().first) its.pop_back();
        if (date == short_day) its.back().second = std::min(its.back().second, closes_early);
        return its;
    }
};
const Hours share{"0930-1600", "0930-1300", {{570, 960}}, 780}, with_a_break{"0900-1130,1230-1500", "0900-1130",
                  {{540, 690}, {750, 900}}, 690},
    longer{"0930-1700", "0930-1300", {{570, 1020}}, 780}, coin{"24x7", "", {{0, 1440}}, 1440},
    nearly_all_day{"1700-1600:23456", "1700-1100", {{1020 - 1440, 960}}, 660};

enum class Ends { by_the_length, of_the_file };

struct Scene {
    const char *name, *chart;  // and the timeframe of the chart
    const Hours &hours, &other;
    Ends ends = Ends::by_the_length;
    bool lacks_an_hour = false;  // of each date, without a trade
    bool told = true;            // the hours of the other symbol
    int length = 60;             // of its bars, in minutes
};

struct Look {
    double price = 0;
    Stamp closes = 0;  // time_close inside the request

    bool operator==(const Look& other) const { return price == other.price && closes == other.closes; }
};

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;
    std::vector<std::vector<double>> arrays;

    // An array holds bars that are shorter than the chart's.
    Script(const Hours& hours, int length, bool with_arrays)
        : with_arrays_(with_arrays), timeframe_(std::to_string(length)) {
        set_syminfo_type(hours.all_day() ? "crypto" : "stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours.text);
        set_syminfo_string("tickerid", "TEST:A");
        // The data begin ahead of the chart, so the first bars of the other symbol count.
        set_syminfo_metadata("security_range_start_ms", static_cast<double>((monday - 40) * whole_day));
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string("TEST:B"), timeframe_, input_tf_, false, false, false);
        if (with_arrays_) register_security_lower_tf_eval(1, std::string("TEST:B"), timeframe_, input_tf_);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        if (id == 0) {
            now_ = {bar.close, time_close()};
            return;
        }
        if (security_lower_tf_sub_bar_index(1) <= 0) array_.clear();
        array_.push_back(bar.close);
    }
    void clear_security(int id) override {
        if (id == 1) array_.clear();
    }
    void on_source_bar(const Bar&) override {
        looks.push_back(now_);
        arrays.push_back(array_);
    }

    const bool with_arrays_;
    const std::string timeframe_;
    Look now_;
    std::vector<double> array_;
};

bool check(const Scene& scene) {
    std::vector<Bar> chart, hours;
    std::vector<Stamp> ends, given, right;  // of the chart's bars, and of the others: as handed in and as they are
    const bool of_weeks = scene.chart == std::string("1W"), of_days = of_weeks || scene.chart == std::string("1D");
    for (int date = 0; date < days; ++date) {
        const Stamp midnight = (monday + date) * whole_day;
        const auto windows = scene.hours.of(date);
        if (of_days && !windows.empty()) {
            chart.push_back({1, 1, 1, 1, 1, midnight + windows.front().first * minute});
            ends.push_back(midnight + windows.back().second * minute);
        }
        for (const auto& [from, to] : windows)
            for (int at = from; !of_days && at < to; at += 30) {
                chart.push_back({1, 1, 1, 1, 1, midnight + at * minute});
                ends.push_back(midnight + (at + 30) * minute);
            }
        for (const auto& [from, to] : scene.other.of(date))
            for (int at = from; at < to; at += scene.length) {
                if (scene.lacks_an_hour && at == from + 180) continue;
                const auto number = static_cast<double>(hours.size() + 1);
                const Stamp opens = midnight + at * minute, by_length = opens + scene.length * minute,
                            end = std::min(by_length, midnight + to * minute);
                hours.push_back({number, number, number, number, 1, opens});
                // A close of its own can be another one than that of the hours.
                right.push_back(scene.ends == Ends::of_the_file ? end - 5 * minute : scene.told ? end : by_length);
                given.push_back(scene.ends == Ends::of_the_file ? right.back() : by_length);
            }
    }

    Script script(scene.hours, scene.length, of_days);
    bool taken = scene.hours.all_day() || script.add_session_correction(20300115, scene.hours.on_the_short_day);
    const auto fact = [&](const char* field, const std::string& text) {
        taken = taken && script.set_symbol_facts("TEST:B", field, text);
    };
    if (scene.told) {
        fact("timezone", "UTC");
        fact("session", scene.other.text);
        if (!scene.other.all_day())
            fact("session_corrections", std::string(short_date) + "=" + scene.other.on_the_short_day);
    }
    taken = taken && script.set_symbol_feed("TEST:B", std::to_string(scene.length), hours.data(), given.data(),
                                            static_cast<int>(hours.size()));
    if (taken) script.run(chart.data(), static_cast<int>(chart.size()), of_days ? "1D" : "30", scene.chart);
    // A chart bar of a week goes on from its Monday to its Friday.
    if (of_weeks) {
        chart = {chart[0], chart[5]};
        ends = {ends[4], ends.back()};
    }
    if (!taken || !script.last_error().empty() || script.looks.size() != ends.size()) {
        std::cerr << "NOT COMPARED [" << scene.name << "]: expected " << ends.size() << " chart bars, got "
                  << script.looks.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0, next = 0;
    for (std::size_t bar = 0; bar < ends.size(); ++bar) {
        std::vector<double> array;  // of all that end in this chart bar
        for (; next < hours.size() && right[next] <= ends[bar]; ++next)
            if (right[next] > chart[bar].timestamp) array.push_back(hours[next].close);
        const Look want = next ? Look{hours[next - 1].close, right[next - 1]} : Look{};
        const Look& got = script.looks[bar];
        const bool arrays_differ = of_days && script.arrays[bar] != array;
        if ((got == want && !arrays_differ) || wrong++) continue;
        std::cerr << "FAIL [" << scene.name << "] chart bar " << bar << ": expected bar " << want.price
                  << " that closes at " << want.closes << ", got " << got.price << " and " << got.closes
                  << "; expected an array of " << array.size() << " bars, got " << script.arrays[bar].size() << '\n';
    }
    if (wrong) std::cerr << "    wrong on " << wrong << " of " << ends.size() << " chart bars\n";
    return !wrong;
}
}  // namespace

int main() {
    const Scene scenes[]{
        {"a share beside a share, a chart of days", "1D", share, share},
        {"a share beside a share, a chart of weeks", "1W", share, share},
        {"a share with a break, a chart of half hours", "30", with_a_break, with_a_break},
        {"a share with a break, a chart of days", "1D", with_a_break, with_a_break},
        {"a share whose file gives the closes", "1D", share, share, Ends::of_the_file},
        {"a share that lacks an hour of each day", "1D", share, share, Ends::by_the_length, true},
        {"a share whose hours nobody has told", "1D", longer, share, Ends::by_the_length, false, false},
        {"a share beside a chart that ends later", "1D", longer, share},
        {"a coin that lacks an hour of each day", "30", coin, coin, Ends::by_the_length, true},
        {"four hours of a market that is shut for one", "1D", nearly_all_day, nearly_all_day, Ends::by_the_length,
         false, true, 240},
        {"two hours of a market that is shut for one, a chart of half hours", "30", nearly_all_day, nearly_all_day,
         Ends::by_the_length, false, true, 120},
    };
    bool ok = true;
    for (const Scene& scene : scenes) ok &= check(scene);
    return ok ? 0 : 1;
}
