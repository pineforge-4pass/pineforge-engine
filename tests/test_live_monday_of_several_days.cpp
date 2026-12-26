#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// Hours with a night apart from the day, such as 1800-0200,0800-1300, put the night of a Monday on Friday's evening.
// "If a market with such a break trades it on Sunday's evening instead, the bars show it: [...] the exchange's own
// daily bars by their stamps. [...] Then time(), time_close() and the time of a requested bar give Sunday's evening,
// for a day, several days, a week and a month." But a file of days "stamped at midnight or at their closes doesn't show
// the evening of its own Mondays" (docs/pages/timeframes.md).
//
// So a bar of several days that is made of daily bars opens where its first day does: at the stamp of that bar, or by
// the hours in a file of closes. It is so whether the run has all bars at once or gets them one by one, and whether its
// history has shown a Monday or not, for the chart's own bars and for those that a chart of single days requests. And
// from the first of them on each daily bar lies in one. A price here is the number of its daily bar, so the open and
// the close of a longer bar name its first one and its last one. The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp monday = native_calendar::native_civil_days(2035, 6, 4);  // day 0
constexpr int last_day = 53;
constexpr const char* longer[]{"2D", "3D", "5D"};

constexpr Stamp at(int day, int hour) { return ((monday + day) * 24 + hour) * 60 * minute; }

struct File {
    const char* name;
    bool closes;
    std::vector<Bar> rows;
    std::vector<Stamp> opens;  // when each of these days opens

    File(const char* called, bool at_closes, int first_day) : name(called), closes(at_closes) {
        for (int day = first_day; day <= last_day; ++day) {
            if (day % 7 > 4) continue;
            const auto price = static_cast<double>(rows.size() + 1);
            const auto evening = at(day - 1, 18), friday = at(day - 3, 18);
            rows.push_back({price, price, price, price, 1, closes ? at(day, 13) : evening});
            opens.push_back(closes && day % 7 == 0 ? friday : evening);
        }
    }
};

struct Script final : source::PineStrategyHost {
    std::vector<Bar> chart, requested[std::size(longer)];

    explicit Script(const char* hours) {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        int id = 0;
        for (const char* const timeframe : longer) register_security_eval(id++, timeframe, input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool whole) override {
        if (whole) requested[id].push_back(bar);
    }
    void on_source_bar(const Bar& bar) override { chart.push_back(bar); }
};

std::string text_of(Stamp time) {
    const auto hours = time / minute / 60 - monday * 24;
    return "day " + std::to_string(hours / 24) + ", " + std::to_string(hours % 24) + ":00";
}

bool right(const std::string& name, const File& file, const std::vector<Bar>& bars) {
    if (bars.size() < 6) {
        std::cerr << "FAIL [" << name << "]: expected bars of several days, got " << bars.size() << '\n';
        return false;
    }
    int wrong = 0;
    auto next = bars.front().open;
    for (const Bar& bar : bars) {
        const auto opens = file.opens[static_cast<std::size_t>(next) - 1];
        if ((bar.open != next || bar.timestamp != opens) && !wrong++)
            std::cerr << "FAIL [" << name << "]: expected the daily bar " << next << " to open one at "
                      << text_of(opens) << ", got the daily bar " << bar.open << " at " << text_of(bar.timestamp)
                      << '\n';
        next = bar.close + 1;
    }
    return !wrong;
}

// `known`: so many daily bars are there when the live run begins, none for a run over all of them at once.
bool check(const char* hours, const char* chart, const File& file, std::size_t known) {
    const auto& rows = file.rows;
    Script script(hours);
    bool played = true;
    if (!known) {
        script.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
        played = script.last_error().empty();
    } else {
        played = script.stream_begin(rows.data(), static_cast<int>(known), "1D", chart);
        for (auto row = known; played && row < rows.size(); ++row) played = script.stream_push_bar(rows[row]);
        played = played && script.stream_end(false);
    }
    const auto name = std::string(hours) + ", days stamped at " + file.name + ", chart " + chart
        + (known ? ", live behind " + std::to_string(known) + " bars" : ", all at once");
    if (!played) {
        std::cerr << "FAIL [" << name << "]: the run stops, '" << script.last_error() << "'\n";
        return false;
    }
    if (std::string(chart) != "1D") return right(name, file, script.chart);
    bool ok = true;
    for (std::size_t id = 0; id < std::size(longer); ++id)
        ok &= right(name + ", request " + longer[id], file, script.requested[id]);
    return ok;
}
}  // namespace

int main() {
    // The last two begin on a Tuesday, so their history of four days has no Monday.
    const File evenings("their evenings", false, 0), closes("their closes", true, 0);
    const File no_monday("their evenings", false, 1), no_monday_closes("their closes", true, 1);
    bool ok = true;
    for (const char* const hours : {"1800-0200,0800-1300", "1800-0200,0800-1300:23456"})
        for (const char* const chart : {"2D", "3D", "5D", "1D"})
            for (const File* const file : {&evenings, &closes}) {
                ok &= check(hours, chart, *file, 0);
                ok &= check(hours, chart, *file, 8);
                ok &= check(hours, chart, file->closes ? no_monday_closes : no_monday, 4);
            }
    return ok ? 0 : 1;
}
