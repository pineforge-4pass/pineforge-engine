#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// "A bar belongs to the chart bar in which it closes, even if it opens earlier" (docs/pages/mtf.md). On a chart of 15
// minutes the bar of two minutes from 10:14 on closes in the chart bar of 10:15. If nothing trades up to 10:30, there
// is no such chart bar, and TradingView shows the bar in no array, as recorded there. The next chart bar had it as its
// first element, with an old time and an old price. One trade anywhere in the chart bar of 10:15 makes that one, and
// the bar of 10:14 is its first element, although it has a single row itself.
//
// It is so for an array that is written in the script, for one that the script makes while it runs, and for one inside
// another request, where the bars of that request count. And it is so whichever way the rows come: the run joins its
// chart from them, they are a feed beside the chart's own bars, or they come live. Then a day can also stop early, and
// the bar that has waited over the night is no element of the next day. The dates are made up.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;
constexpr int day = 1440, opens = 540, closes = 1020;  // the hours are 0900-1700, in minutes from midnight
constexpr std::int64_t wednesday = native_calendar::native_civil_days(2030, 3, 6) * day;
constexpr std::int64_t stamp(int time) { return (wednesday + time) * minute; }
constexpr int time_of(std::int64_t ms) { return static_cast<int>(ms / minute - wednesday); }

// An element by its opening and by its number of rows, and the arrays by the opening of the bar that holds them.
using Array = std::vector<std::pair<int, int>>;
using Arrays = std::map<int, Array>;

struct Scene {
    const char* name;
    int chart, length;       // of the chart's bars and of the elements, in minutes
    std::vector<int> times;  // of the rows, each of one minute, on Wednesday and on Thursday
};
std::vector<int> times_without(int from, int until, int alone = -1) {
    std::vector<int> times;
    for (const int date : {0, day})
        for (int time = opens; time < closes; ++time)
            if (date || time < from || until <= time || time == alone) times.push_back(date + time);
    return times;
}

int opening(int time, int length) {
    const int first = time / day * day + opens;
    return first + (time - first) / length * length;
}
Arrays by_the_page(const Scene& scene) {
    Arrays arrays;
    std::map<int, int> elements;
    for (const int time : scene.times) {
        arrays[opening(time, scene.chart)];
        ++elements[opening(time, scene.length)];
    }
    for (const auto& [open, rows] : elements) {
        const int last = std::min(open + scene.length, open / day * day + closes) - 1;
        if (const auto bar = arrays.find(opening(last, scene.chart)); bar != arrays.end())
            bar->second.push_back({open, rows});
    }
    return arrays;
}

std::vector<Bar> bars_of(const std::vector<int>& times, int length) {
    std::vector<Bar> bars;
    for (const int time : times) {
        const auto open = stamp(opening(time, length));
        if (bars.empty() || bars.back().timestamp != open) bars.push_back({1, 1, 1, 1, 0, open});
        bars.back().volume += 1;
    }
    return bars;
}

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Array array;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete) array.push_back({time_of(bar.timestamp), static_cast<int>(bar.volume)});
        }, [&] { array.clear(); });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

enum class Kind { written, made, inside };
constexpr const char* kinds[]{"written", "made while it runs", "inside another request"};

struct Script final : source::PineStrategyHost {
    Arrays arrays;

    Script(const Scene& asked, Kind asks) : scene(asked), kind(asks) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1700");
        runtime_contexts().enable_history();
    }

private:
    const Scene& scene;
    const Kind kind;
    Array written_;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (kind == Kind::written) register_security_lower_tf_eval(0, std::to_string(scene.length), input_tf_);
        if (kind == Kind::inside) register_security_eval(0, std::to_string(scene.chart), input_tf_, false, false);
    }
    const Array& made() {
        const auto timeframe = std::to_string(scene.length);
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe, false, false, true));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).array;
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (!complete) return;
        if (kind == Kind::inside) {
            arrays[time_of(bar.timestamp)] = made();
            return;
        }
        if (security_lower_tf_sub_bar_index(0) == 0) written_.clear();
        written_.push_back({time_of(bar.timestamp), static_cast<int>(bar.volume)});
    }
    void clear_security(int) override { written_.clear(); }
    void on_source_bar(const Bar& bar) override {
        if (kind != Kind::inside) arrays[time_of(bar.timestamp)] = kind == Kind::made ? made() : written_;
    }
};

std::string text(const Arrays& arrays, int open) {
    const auto bar = arrays.find(open);
    if (bar == arrays.end()) return "no such bar";
    std::string out = std::to_string(bar->second.size()) + " elements";
    for (const auto& [time, rows] : bar->second)
        out += ", " + std::to_string(time / 60) + ':' + std::to_string(time % 60) + " of " + std::to_string(rows);
    return out;
}

enum class Way { joined, beside, live };
constexpr const char* ways[]{"joined from the rows", "with the rows beside it", "live"};

bool check(const Scene& scene, Way way, Kind kind) {
    const auto chart = std::to_string(scene.chart);
    const auto rows = bars_of(scene.times, 1), bars = bars_of(scene.times, scene.chart);
    const auto name = std::string(scene.name) + ", an array " + kinds[static_cast<int>(kind)] + ", a chart "
        + ways[static_cast<int>(way)];
    Script script(scene, kind);
    if (way == Way::joined) {
        script.run(rows.data(), static_cast<int>(rows.size()), "1", chart);
    } else if (way == Way::beside) {
        if (script.set_aux_security_feed(rows.data(), static_cast<int>(rows.size()), "1"))
            script.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    } else {
        constexpr std::size_t known = 30;
        bool goes_on = script.stream_begin(rows.data(), static_cast<int>(known), "1", chart);
        for (std::size_t i = known; goes_on && i < rows.size(); ++i) {
            // No minute is missing before a time that the run has been told.
            if (rows[i].timestamp - rows[i - 1].timestamp > minute)
                goes_on = script.stream_advance_time(rows[i].timestamp);
            goes_on = goes_on && script.stream_push_bar(rows[i]);
        }
    }
    const auto want = by_the_page(scene);
    if (!script.last_error().empty() || script.arrays.size() != want.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << want.size() << " bars and no error, got "
                  << script.arrays.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    for (const auto& [open, array] : want) {
        if (const auto got = script.arrays.find(open); got != script.arrays.end() && got->second == array) continue;
        std::cerr << "FAIL [" << name << "] in the bar of " << open / 60 << ':' << open % 60 << ": expected "
                  << text(want, open) << "; got " << text(script.arrays, open) << '\n';
        return false;
    }
    return true;
}
}  // namespace

int main() {
    const Scene scenes[]{{"nothing from 10:15 to 10:31", 15, 2, times_without(615, 631)},
                         {"one trade from 10:15 to 10:31", 15, 2, times_without(615, 631, 620)},
                         {"nothing from 10:15 to 10:50", 15, 2, times_without(615, 650)},
                         {"nothing from 11:00 to 12:03", 60, 7, times_without(660, 723)}};
    const Scene early{"nothing from 12:15 on", 15, 2, times_without(735, day)};
    bool ok = true;
    for (const Kind kind : {Kind::written, Kind::made, Kind::inside}) {
        for (const Scene& scene : scenes)
            for (const Way way : {Way::joined, Way::beside, Way::live}) ok &= check(scene, way, kind);
        ok &= check(early, Way::live, kind);
    }
    return ok ? 0 : 1;
}
