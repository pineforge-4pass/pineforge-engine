#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

// The exchange's file of days can have a bar without volume for a date on which nobody trades. It is flat, or it repeats
// the four prices of the bar in front of it, as in a table that somebody has filled up with days. If the run was told
// that this date is off, or if it is a Saturday, "that date is no day, and the run reads the file without this bar"
// (docs/pages/mtf.md). So the day behind it follows the day in front of it. With lookahead `close[1]` had the last
// price of the running day there, hours before anybody could know it.
//
// If the same host runs once more, on bars that show trading on that Saturday, its bar on file is a day like the others.
// So is such a bar for a date that the hours name and nobody has told off.
//
// The chart can also trade in the hours of such a bar. In front of a day off, as for a storm, the night trades alone,
// and it counts for the next day. The exchange has one bar for both, stamped where that night opens, and this one can be
// flat and without volume, too. It is the next day's own bar, and the day in front of it is over at its own close.
//
// The chart has bars of an hour. The dates and the prices are made up: each day closes at its number and trades two
// points around it, and the flat bar has half a point more than the day in front of it.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
constexpr Stamp monday = native_calendar::native_civil_days(2031, 3, 3);
constexpr int days = 12, saturday = 5, wednesday = 9;  // from that Monday on; the Wednesday is the 12th
constexpr int opens = 9, closes = 15;

enum class Stamps { date, opening, close };
constexpr const char* stamp_names[]{"stamped with its date", "stamped at its opening", "stamped at its close"};

struct Look {
    double last = 0;    // the last whole day
    double before = 0;  // with lookahead, the day in front of the running one
};

struct Script final : source::PineStrategyHost {
    std::vector<Look> looks;

    explicit Script(const char* session = "0900-1500") {
        set_syminfo_timezone("UTC");
        set_syminfo_session(session);
        set_syminfo_type("futures");
    }
    void forget() {
        looks.clear();
        given_.clear();
        now_ = {};
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1D", input_tf_, false, false);
        register_security_eval(1, "1D", input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        if (id == 0) {
            if (whole) now_.last = bar.close;
            return;
        }
        if (given_.empty() || given_.back().timestamp != bar.timestamp) given_.push_back(bar);
        else given_.back() = bar;
        now_.before = given_.size() > 1 ? given_[given_.size() - 2].close : 0;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override { looks.push_back(now_); }

    std::vector<Bar> given_;
    Look now_;
};

struct Scene {
    int idle;  // the date with the flat bar
    Stamps stamps;
    bool told;             // that it is off
    bool repeats = false;  // its bar has the four prices of the one in front of it, and isn't flat
    bool trades = false;   // the chart has bars on it
};

// `right`: what each bar of the chart has to show. With `once_more` the host has run already and still has the file.
bool play(Script& script, const std::string& name, const std::vector<Bar>& hours, const std::vector<Bar>& file,
          const std::vector<Look>& right, bool told, bool once_more = false) {
    bool taken = once_more || script.set_native_security_feed("1D", file.data(), static_cast<int>(file.size()));
    if (told) taken = taken && script.add_session_holiday(20310312);
    script.forget();
    if (taken) script.run(hours.data(), static_cast<int>(hours.size()), "60", "60");
    if (!taken || !script.last_error().empty() || script.looks.size() != hours.size()) {
        std::cerr << "NOT COMPARED " << name << ": " << script.looks.size() << " of " << hours.size()
                  << " chart bars, '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0;
    for (std::size_t bar = 0; bar < hours.size(); ++bar) {
        const Look &is = script.looks[bar], &want = right[bar];
        if ((is.last == want.last && is.before == want.before) || wrong++) continue;
        std::cerr << "FAIL " << name << " on chart bar " << bar << ": expected " << want.last
                  << " for the last whole day and " << want.before << " for the one in front of the running day, got "
                  << is.last << " and " << is.before << '\n';
    }
    if (wrong) std::cerr << "    wrong on " << wrong << " of " << hours.size() << " chart bars\n";
    return !wrong;
}

bool check(Script& script, const Scene& scene, bool once_more = false) {
    const bool is_day = scene.trades || (scene.idle == wednesday && !scene.told);
    std::vector<Bar> hours, file;
    std::vector<Look> right;  // on each bar of the chart
    double last = 0;          // of the last day so far
    for (int date = 0; date < days; ++date) {
        const bool idle = date == scene.idle;
        if (date % 7 > 4 && !idle) continue;
        const double price = !idle ? date + 1 : scene.repeats ? last : last + 0.5, around = idle ? 0 : 2;
        const int stamp = scene.stamps == Stamps::date ? 0 : scene.stamps == Stamps::opening ? opens : closes;
        file.push_back({price, price + around, price - around, price, idle ? 0.0 : 6.0, 0});
        if (idle && scene.repeats) file.back() = {last, last + 2, last - 2, last, 0, 0};
        file.back().timestamp = (monday + date) * whole_day + stamp * hour;
        for (int at = opens; at < closes && (!idle || scene.trades); ++at) {
            const double range = at == opens ? around : 0;
            hours.push_back({price, price + range, price - range, price, 1, (monday + date) * whole_day + at * hour});
            right.push_back({at + 1 == closes ? price : last, last});
        }
        if (!idle || is_day) last = price;
    }
    const std::string name = std::string(scene.repeats ? "[a bar that repeats the one in front, for a " : "[a flat bar for a ")
        + (scene.idle == saturday ? "Saturday, " : "Wednesday, ")
        + stamp_names[static_cast<int>(scene.stamps)] + (scene.told ? ", told as a day off" : "")
        + (scene.trades ? ", on which the chart trades" : "") + (once_more ? ", the second run]" : "]");
    return play(script, name, hours, file, right, scene.told, once_more);
}

// The night in front of the Wednesday trades alone, and behind it only Thursday's day part does. One flat bar on file
// stands for both.
bool check_night(bool told) {
    std::vector<Bar> hours, file;
    std::vector<Look> right;
    double last = 0;
    for (int date = 0; date < days; ++date) {
        if (date % 7 > 4 || date == wednesday) continue;
        const bool flat = date == wednesday + 1;
        const int evening = date - (flat ? 2 : date % 7 ? 1 : 3);  // a Monday's night is on Friday's
        const double price = date + 1, filed = flat ? last + 0.5 : price, around = flat ? 0 : 2;
        file.push_back({filed, filed + around, filed - around, filed, flat ? 0.0 : 18.0,
                        (monday + evening) * whole_day + 17 * hour});
        const auto trade = [&](int day, int from, int until) {
            for (int at = from; at < until; ++at) {
                const double range = at == 17 ? 2 : 0;
                hours.push_back({price, price + range, price - range, price, 1, (monday + day) * whole_day + at * hour});
                right.push_back({day == date && at + 1 == closes ? filed : last, last});
            }
        };
        trade(evening, 17, 29);
        trade(date, opens, closes);
        last = filed;
    }
    Script script("1700-0500,0900-1500");
    return play(script, std::string("[a flat bar for the night in front of a Wednesday off and for the Thursday")
                            + (told ? ", told as a day off]" : "]"), hours, file, right, told);
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool repeats : {false, true})
        for (const Stamps stamps : {Stamps::date, Stamps::opening, Stamps::close})
            for (const bool told : {true, false}) {
                Script script;
                ok &= check(script, {wednesday, stamps, told, repeats});
            }
    Script script;
    ok &= check(script, {saturday, Stamps::date, false});
    ok &= check(script, {saturday, Stamps::date, false, false, true}, true);
    for (const bool told : {true, false}) ok &= check_night(told);
    return ok ? 0 : 1;
}
