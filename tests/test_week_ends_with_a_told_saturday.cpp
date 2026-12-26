#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// A day can open on the evening before its date, and a Monday on Friday's evening, as with
// 1800-1730:3456|1800F3-2300F3,0800-1730:2. The run was told that a Saturday trades, with Friday's evening, and when
// the Monday behind it opens: on its own morning, or on the evening of the Saturday. The week and the month that end
// with this Saturday last up to its close. A chart of hours shows them with the Saturday's last bar and not before it,
// and in a chart of weeks or months that the run joins from hours the Saturday lies in them. On a chart of days that
// carry their dates the Saturday's bar ends them, too: Monday's is stamped at midnight, ahead of its opening, and
// begins the next ones all the same.
//
// The hours, the dates and the prices are made up. Each row trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* hours = "1800-1730:3456|1800F3-2300F3,0800-1730:2";
constexpr Stamp minute = 60'000;
constexpr Stamp january = native_calendar::native_civil_days(2035, 1, 1);  // day 0, a Monday, in UTC
constexpr int last_day = 120, saturday = 89;                               // 31 March

struct Scene {
    const char *name, *monday;  // the hours that the run was told for the Monday behind the Saturday
    bool evening;               // whether these begin on the Saturday
};
constexpr Scene scenes[]{{"the Monday opens on its morning", "0800-1730", false},
                         {"the Monday opens on the Saturday's evening", "1800F2-2300F2,0800-1730", true}};

struct Row {
    Bar bar;
    int day;  // for which it counts
};

// The rows of an hour, or the days made of them, each stamped at midnight of its date.
std::vector<Row> rows_of(const Scene& scene, bool days) {
    std::vector<Row> rows;
    double price = 0;
    const auto add = [&](int day, int on, int from, int until) {
        for (int time = from; time < until; time += 60) {
            ++price;
            if (days && !rows.empty() && rows.back().day == day) {
                rows.back().bar.close = rows.back().bar.high = price;
                continue;
            }
            const auto stamp = days ? Stamp{day} * 1440 : Stamp{on} * 1440 + time;
            rows.push_back({{price, price, price, price, 1, (january * 1440 + stamp) * minute}, day});
        }
    };
    for (int day = 0; day <= last_day; ++day) {
        const int weekday = day % 7;  // Monday is 0
        if (weekday > 0 && weekday < 5) add(day, day - 1, 1080, 1440 + 1050);
        if (weekday && day != saturday) continue;
        const bool behind = day == saturday + 2;
        if (!behind || scene.evening) add(day, weekday ? day - 1 : behind ? saturday : day - 3, 1080, 1380);
        add(day, day, 480, 1050);
    }
    return rows;
}

const std::vector<std::string> periods{"1W", "1M"};
int period_of(std::size_t unit, int day) {
    return unit ? native_calendar::native_civil_date(january + day).month : day / 7;
}

struct Script final : source::PineStrategyHost {
    std::vector<double> closes;              // of the chart's bars
    std::vector<std::vector<double>> shown;  // by the requests on each of them
    bool taken;

    explicit Script(const Scene& scene) : known_(periods.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
        taken = add_session_correction(20350331, "1800F-2300F,0800-1730")
            && add_session_correction(20350402, scene.monday);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (script_tf_ != input_tf_) return;
        for (std::size_t unit = 0; unit < periods.size(); ++unit)
            register_security_eval(static_cast<int>(unit), periods[unit], input_tf_, false, false);
    }
    void evaluate_security(int unit, const Bar& bar, bool complete) override {
        if (complete) known_[static_cast<std::size_t>(unit)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        closes.push_back(bar.close);
        shown.push_back(known_);
    }

private:
    std::vector<double> known_;
};

bool check(const Scene& scene, const std::string& input, const std::string& chart) {
    const auto rows = rows_of(scene, input == "1D");
    std::vector<Bar> bars;
    for (const Row& row : rows) bars.push_back(row.bar);
    Script script(scene);
    script.run(bars.data(), static_cast<int>(bars.size()), input, chart);
    const auto name = std::string(scene.name) + ", rows of " + input + ", chart " + chart;
    if (!script.taken || !script.last_error().empty()) {
        std::cerr << "FAIL [" << name << "]: '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t unit = 0; unit < periods.size(); ++unit) {
        const bool joined = chart == periods[unit];
        if (!joined && chart != input) continue;
        double want = 0;       // the close of the last week or month that is over
        std::size_t over = 0;  // how many of them are
        // What is over with the last row depends on the ones that aren't there.
        for (std::size_t i = 0; i + 1 < rows.size(); ++i) {
            const bool ends = period_of(unit, rows[i].day) != period_of(unit, rows[i + 1].day);
            if (ends) want = rows[i].bar.close;
            if (joined && !ends) continue;
            const auto at = joined ? over++ : i;
            const auto got = at >= script.closes.size() ? 0 : joined ? script.closes[at] : script.shown[at][unit];
            if (got == want) continue;
            std::cerr << "FAIL [" << name << "] " << periods[unit] << " on row " << i + 1 << ", which counts for day "
                      << rows[i].day << ": expected the close " << want << ", got " << got << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes)
        for (const char* const input : {"60", "1D"})
            for (const char* const chart : {input, "1W", "1M"}) ok &= check(scene, input, chart);
    return ok ? 0 : 1;
}
