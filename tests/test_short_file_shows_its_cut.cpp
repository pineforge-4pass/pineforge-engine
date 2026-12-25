#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// The midnight of another place can cut the exchange's daily or monthly file inside the hours of the market. "In a
// short file, where days off and missing rows lie between all the bars stamped at the cut, two of them are enough if
// the bars in front of these have the volume of just the rows up to there" (docs/pages/mtf.md). Then "each of its bars
// lasts from its stamp to the next one" (the same page). So without lookahead a request shows the last bar whose last
// price has come by the end of the chart bar, and with lookahead the one that holds the chart bar's first price. A
// month on file can begin with an evening that trades on a day off, of which nobody has told the run. It opens with
// that and has its volume, too.
//
// Without volumes a bar shows that it goes on up to the next stamp by a high or a low that only the rows behind the
// next opening have reached. And "where the hours leave no close between two days, as 24x7 and 1700-1700, a bar that is
// cut lasts from its stamp to the next one" (the same page). There a day that trades in its last row alone has the
// stamp of that row, not that of the cut. The day behind it can lack its first rows, and it is cut as the others are.
//
// Other files have odd stamps as well, and none of these cuts anything: each day is over with its own close. The
// exchange can leave out the first rows of a day. Then the bar in front of it has none of these. Or a day trades in its
// last row alone, two days running, and has the stamp of that row.
//
// A file of months can be cut at a midnight and leave out the few hours of a Sunday in front of it. Its first month has
// rows from ahead of its stamp. Then no volume tells the cut, and no close where the exchange has its own. But two
// months open with the row at their stamp and not with the first one of that session. Whole months that only have such
// a stamp open with the session, and each is over with its own last day.
//
// The dates and the prices are made up: each row trades at its number, counted from 1 on, and has a volume of its own.
// A bar on file closes a quarter above its last row.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int row_length = 30;
constexpr Stamp monday = native_calendar::native_civil_days(2031, 2, 24);  // Friday ends its month

struct Gap {
    int date, from, until;  // in minutes of the date
};
struct Scene {
    const char* name;
    const char* hours;
    int opens, closes;       // in minutes of a date, below 0 on the evening before
    std::vector<int> dates;  // counted from the Monday on
    std::vector<Gap> gaps;   // where rows are missing
    char file = 'D';
    int cut = 0;             // the time of the day at which the file is cut, or 0 for none
    int evening = -1;        // the date that trades for an hour behind its close alone
    std::vector<int> late;   // the dates of a file without a cut whose bars begin at 11:00 only
    bool volumes = true;     // of the bars on file
    bool unlisted = true;    // played without a list of all trading days as well
    bool midnights = false;  // each bar has the midnight of its first date for its stamp
};
std::vector<int> weekdays(int count, int from = 0) {
    std::vector<int> out;
    for (int date = from; date < count; ++date)
        if (date % 7 < 5) out.push_back(date);
    return out;
}
std::vector<Scene> all_scenes() {
    return {
        {"a day off and a last row alone", "0930-1600", 570, 960, {0, 1, 3, 4}, {{0, 660, 690}, {4, 660, 930}}, 'D',
         660},
        {"a row is missing at every other cut", "1800-1700", -360, 1020, {0, 1, 2, 3, 4, 7, 8},
         {{1, 960, 990}, {3, 960, 990}, {7, 960, 990}}, 'D', 960},
        {"without volumes", "1800-1700", -360, 1020, weekdays(12), {}, 'D', 960, -1, {}, false},
        // The last bar has no row until an hour behind the cut. Without a list the one in front waits for that row.
        {"a cut behind the opening, two days trade in their last row alone", "1700-1700", -420, 1020, {0, 1, 2, 3, 4},
         {{0, -420, -360}, {2, -420, 990}, {3, -420, 990}, {4, -360, -300}}, 'D', 1080, -1, {}, true, false},
        {"months, the first one begins with an evening", "0930-1600", 570, 960, weekdays(40), {}, 'M', 660, 0},
        {"no cut, two days begin late on file", "0930-1600", 570, 960, {0, 1, 2, 3, 4, 7, 8, 9}, {}, 'D', 0, -1,
         {2, 7}},
        {"no cut, two days trade in their last row alone", "1700-1700", -420, 1020, weekdays(12),
         {{2, -420, 990}, {3, -420, 990}, {4, -420, -300}}},
        // From 28 April on. May begins with a Thursday and June with a Sunday.
        {"months cut at midnight without a Sunday's hours", "1800-1700", -360, 1020, weekdays(110, 63), {}, 'M', 1440,
         -1, {}, true, true, true},
        {"no cut, whole months stamped at midnight", "1800-1700", -360, 1020, weekdays(110, 63), {}, 'M', 0, -1, {},
         true, false, true},
    };
}

// The numbers of the first and the last row of a bar.
using Held = std::pair<int, int>;
struct Data {
    std::vector<Bar> rows, file;
    std::vector<Held> bars;  // those on file
    SessionDates list;
};
Data all_data(const Scene& scene) {
    Data out;
    Stamp held = 0;  // the day or the month on file of the last bar
    for (const int date : scene.dates) {
        const auto midnight = (monday + date) * 1440;
        const bool evening = date == scene.evening;
        const int opens = evening ? scene.closes : scene.opens, closes = evening ? scene.closes + 60 : scene.closes;
        for (int at = opens; at < closes; at += row_length) {
            if (std::any_of(scene.gaps.begin(), scene.gaps.end(), [&](const Gap& gap) {
                    return gap.date == date && gap.from <= at && at < gap.until;
                })) continue;
            const int number = static_cast<int>(out.rows.size()) + 1;
            const double price = number, volume = 1 + number * 7 % 11;
            out.rows.push_back({price, price + 0.5, price - 0.5, price, volume, (midnight + at) * minute});
            if (at < 660 && std::find(scene.late.begin(), scene.late.end(), date) != scene.late.end()) continue;
            // The other place has the next date from the cut on.
            const auto day = scene.cut ? (midnight + at - scene.cut) / 1440 + 1 : monday + date;
            const auto period = scene.file == 'M' ? native_calendar::native_civil_date(day).month : day;
            if (out.bars.empty() || period != held) {
                if (scene.midnights && scene.cut && !out.bars.empty() && at < 0) continue;  // a Sunday's hours
                out.bars.emplace_back(number, number);
                out.file.push_back(out.rows.back());
                if (scene.midnights) out.file.back().timestamp = midnight * minute;
            } else {
                out.bars.back().second = number;
                out.file.back().high = price + 0.5;
                out.file.back().volume += volume;
            }
            out.file.back().close = price + 0.25;
            held = period;
        }
        out.list.emplace_back((midnight + opens) * minute, (midnight + closes) * minute);
    }
    if (!scene.volumes)
        for (Bar& bar : out.file) bar.volume = 0;
    return out;
}

enum class Way {
    written,  // the requests stand in the script's text
    plain,    // so, and none of them has lookahead
    made      // the script makes them while it runs
};

struct Script final : source::PineStrategyHost {
    const std::string unit;
    const std::vector<bool>& ahead;  // of each request, whether it has lookahead
    const bool during;
    std::vector<std::vector<Bar>> reads;
    std::vector<Held> rows;  // of each chart bar

    // What a compiled script builds for a request that is made while it runs.
    struct Made final : RuntimeContextEvaluator {
        source::PineRuntimeSecurityCursor cursor;
        Bar value{};

        explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
        void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
            cursor.feed(event, [&](const Bar& bar, bool complete) {
                if (complete || cursor.lookahead_on) value = bar;
            }, [] {});
        }
        std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
    };

    Script(const Scene& scene, const std::vector<bool>& requests, Way way)
        : unit(1, scene.file), ahead(requests), during(way == Way::made), now_(requests.size()) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(scene.hours);
        if (way != Way::plain) runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; !during && i < ahead.size(); ++i)
            register_security_eval(static_cast<int>(i), unit, input_tf_, ahead[i], false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto place = static_cast<std::size_t>(id);
        if (complete || ahead[place]) now_[place] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; during && i < ahead.size(); ++i) {
            auto& service = runtime_contexts();
            const std::uint64_t place = i;
            const auto handle = service.get_or_create({place, unit, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(unit, ahead[i], false, false));
            });
            service.advance(handle, runtime_security_frontier());
            now_[i] = dynamic_cast<const Made&>(service.published(handle)).value;
        }
        reads.push_back(now_);
        rows.emplace_back(static_cast<int>(bar.open), static_cast<int>(bar.close));
    }

    std::vector<Bar> now_;
};

std::string text(int first, int last) { return std::to_string(first) + '-' + std::to_string(last); }
std::string shown(const Bar& bar) {
    return bar.open > 0 ? text(static_cast<int>(bar.open), static_cast<int>(bar.close)) : "nothing";
}

bool check(const Scene& scene, bool listed, const std::string& chart, Way way) {
    const auto name = std::string(scene.name) + (listed ? ", with a list of all trading days" : "") + ", chart " + chart
        + (way == Way::made ? ", made while it runs" : way == Way::plain ? ", plain" : ", written in the script");
    const auto data = all_data(scene);
    std::vector<bool> ahead{false};
    // A first month that is stamped behind its first rows isn't asked with lookahead.
    if (way != Way::plain && scene.cut && !scene.midnights) ahead.push_back(true);
    Script script(scene, ahead, way);
    if ((!listed || script.set_symbol_calendar(data.list))
        && script.set_native_security_feed(script.unit, data.file.data(), static_cast<int>(data.file.size())))
        script.run(data.rows.data(), static_cast<int>(data.rows.size()), "30", chart);
    if (!script.last_error().empty() || script.reads.size() < 6) {
        std::cerr << "NOT COMPARED [" << name << "]: expected chart bars and no error, got " << script.reads.size()
                  << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0;
    for (std::size_t i = 0; i < ahead.size(); ++i)
        // Nothing tells whether the bar goes on with which both the data and the file end.
        for (std::size_t at = 0; at + 1 < script.reads.size(); ++at) {
            const auto [first, last] = script.rows[at];
            const Held* found = nullptr;
            for (const Held& bar : data.bars)
                if (ahead[i] ? bar.first <= first : bar.second <= last) found = &bar;
            const auto want = found ? text(found->first, found->second) : "nothing";
            const auto got = shown(script.reads[at][i]);
            if (want == got || wrong++ > 2) continue;
            std::cerr << "FAIL [" << name << "] \"" << script.unit << '"' << (ahead[i] ? " with lookahead" : "")
                      << " on the chart bar of rows " << first << '-' << last << ": expected " << want << ", got "
                      << got << '\n';
        }
    if (wrong > 3) std::cerr << "     and " << wrong - 3 << " more\n";
    return wrong == 0;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : all_scenes())
        for (const bool listed : {false, true}) {
            if (!listed && !scene.unlisted) continue;
            for (const char* const chart : {"30", "60", "240"})
                for (const Way way : {Way::written, Way::plain, Way::made}) ok &= check(scene, listed, chart, way);
        }
    return ok ? 0 : 1;
}
