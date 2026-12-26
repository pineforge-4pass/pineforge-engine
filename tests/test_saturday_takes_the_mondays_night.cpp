#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// Hours can put the night of a Monday on Friday's evening: 1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2. If the
// Saturday in between trades, that evening is its own, and the Monday opens on the evening of the Saturday. The run was
// told of it, by hours of its own for the Saturday or by the list of all trading days. So the week goes on up to the
// Saturday's close, and nobody knows its last price on the Friday: a chart of hours doesn't show it there from its rows
// alone, and not from days, weeks and months on file, whether these are stamped where they open or carry their dates.
//
// The hours, the dates and the prices are made up. Each row trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr const char* hours = "1500F-0500,0845-1345:3456|1500F3-0500F2,0845-1345:2";
constexpr Stamp minute = 60'000;
constexpr Stamp january = native_calendar::native_civil_days(2035, 1, 1);  // day 0, a Monday, in UTC
constexpr int last_day = 60, saturday = 40;                                // 10 February
constexpr int live_from = 49;

enum class Told { own_hours, list };
enum class File { none, by_opening, by_date };
struct Scene {
    const char* name;
    Told told;
    File file;
};
constexpr Scene scenes[]{
    {"hours of its own, no file", Told::own_hours, File::none},
    {"hours of its own, files by opening", Told::own_hours, File::by_opening},
    {"hours of its own, files by date", Told::own_hours, File::by_date},
    {"on the list, no file", Told::list, File::none},
    {"on the list, files by opening", Told::list, File::by_opening},
    {"on the list, files by date", Told::list, File::by_date},
};

struct Row {
    Bar bar;
    int day;  // for which it counts
};
Stamp at(int day, int time) { return ((january + day) * 1440 + time) * minute; }
// The evening on which a day opens: that of the last trading day before it.
int evening_of(int day) { return day % 7 ? day - 1 : day == saturday + 2 ? saturday : day - 3; }

std::vector<Row> rows() {
    std::vector<Row> all;
    const auto add = [&](int day, int on, int from, int until) {
        for (int time = from; time < until; time += 60) {
            const auto price = static_cast<double>(all.size() + 1);
            all.push_back({{price, price, price, price, 1, at(on, time)}, day});
        }
    };
    for (int day = 0; day <= last_day; ++day) {
        if (day % 7 > 4 && day != saturday) continue;  // Monday is 0
        add(day, evening_of(day), 900, 1740);
        add(day, day, 525, 825);
    }
    return all;
}

const std::vector<std::string> asked{"1D", "1W", "1M"};
int period_of(std::size_t unit, int day) {
    return unit == 0 ? day : unit == 1 ? day / 7 : native_calendar::native_civil_date(january + day).month;
}

std::vector<Bar> on_file(std::size_t unit, bool by_date) {
    std::vector<Bar> bars;
    int before = -1;
    for (const Row& row : rows()) {
        if (period_of(unit, row.day) != before) {
            bars.push_back(row.bar);
            if (by_date) bars.back().timestamp = at(row.day, 0);
        }
        before = period_of(unit, row.day);
        bars.back().close = bars.back().high = row.bar.close;
        bars.back().volume += 1;
    }
    return bars;
}

struct Script final : source::PineStrategyHost {
    std::vector<std::vector<double>> shown;  // what the requests show on each chart bar
    bool taken = true;

    explicit Script(const Scene& scene) : known_(asked.size()) {
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
        if (scene.told == Told::own_hours) taken = add_session_correction(20350210, "1500-0500,0845-1345");
        SessionDates::Values days;
        for (int day = 0; day <= last_day; ++day)
            if (day % 7 < 5 || day == saturday) days.emplace_back(at(evening_of(day), 900), at(day, 825));
        if (scene.told == Told::list) taken = set_symbol_calendar(SessionDates(days));
        for (std::size_t unit = 0; scene.file != File::none && unit < asked.size(); ++unit) {
            const auto bars = on_file(unit, scene.file == File::by_date);
            taken = taken && set_native_security_feed(asked[unit], bars.data(), static_cast<int>(bars.size()));
        }
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t unit = 0; unit < asked.size(); ++unit)
            register_security_eval(static_cast<int>(unit), asked[unit], input_tf_, false, false);
    }
    void evaluate_security(int unit, const Bar& bar, bool complete) override {
        if (complete) known_[static_cast<std::size_t>(unit)] = bar.close;
    }
    void on_source_bar(const Bar&) override { shown.push_back(known_); }

private:
    std::vector<double> known_;
};

// `live`: the rows from day `live_from` on come one by one behind a history with the Saturday. Such a run has no files.
bool check(const Scene& scene, bool live) {
    const auto all = rows();
    std::vector<Bar> bars;
    for (const Row& row : all) bars.push_back(row.bar);
    Script script(scene);
    bool goes = script.taken;
    if (live) {
        const auto behind = std::find_if(all.begin(), all.end(), [](const Row& row) { return row.day >= live_from; });
        const auto known = static_cast<std::size_t>(behind - all.begin());
        goes = goes && script.stream_begin(bars.data(), static_cast<int>(known), "60", "60");
        for (auto i = known; goes && i < bars.size(); ++i) goes = script.stream_push_bar(bars[i]);
        goes = goes && script.stream_end(false);
    } else if (goes) {
        script.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    }
    const std::string name = std::string(scene.name) + (live ? ", in the history of a live run" : "");
    if (!goes || !script.last_error().empty() || script.shown.size() != all.size()) {
        std::cerr << "FAIL [" << name << "]: " << script.shown.size() << " chart bars of " << all.size() << ", '"
                  << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t unit = 0; unit < asked.size(); ++unit) {
        double want = 0;  // the close of the last day, week or month that is over
        // What is over with the last row depends on the ones that aren't there.
        for (std::size_t i = 0; i + 1 < all.size(); ++i) {
            if (period_of(unit, all[i].day) != period_of(unit, all[i + 1].day)) want = all[i].bar.close;
            if (script.shown[i][unit] == want) continue;
            std::cerr << "FAIL [" << name << "] " << asked[unit] << " on row " << i + 1 << ", which counts for day "
                      << all[i].day << ": expected the close " << want << ", got " << script.shown[i][unit] << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes) ok &= check(scene, false);
    for (const Scene& scene : scenes)
        if (scene.file == File::none) ok &= check(scene, true);
    return ok ? 0 : 1;
}
