#include <pineforge/na.hpp>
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

// The list of all trading days can open a date at another time than the usual hours do, and the bars of a chart
// count from the usual opening all the same. "One of these bars can open ahead of the listed hours. If it trades
// inside them, it counts for that date all the same, with all of its rows" (docs/pages/timeframes.md): in a
// requested day and week, known before the run or made during it, with lookahead and without. A bar that lies
// beside the listed hours as a whole is in no day. A chart of days has the last row of each date.
//
// time("D") and time_close("D") give the listed opening and close on each bar that opens in the listed hours.
// One that opens ahead of them, but in the usual hours, has the usual opening and close, as in 1.16.0. One that
// opens outside all hours has none, as on any other date. timeframe.change("D") is true once on each date, on
// its first bar with an opening.
//
// The k-th row trades at k, with a volume of one. So a bar shows the number of its last row and how many rows
// it holds. The dates and the hours are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr const char* zone = "UTC";
constexpr const char* hours = "0900-1500:23456";
constexpr int opening = 540, closing = 900;  // these hours, in minutes of the date

struct Scene {
    const char* name;
    int date;           // day 0 is Monday, 10 March 2031
    int opens, closes;  // its hours on the list
    int first;          // its first row
};
const std::vector<Scene> scenes{{"at half past ten", 4, 630, 900, 630},
                                {"an hour late", 4, 600, 900, 600},
                                {"late in the morning, with rows ahead of it", 4, 690, 900, 540},
                                {"in the last hour", 4, 840, 900, 840},
                                {"at the usual close", 4, 900, 1020, 900},
                                {"early", 4, 420, 900, 420},
                                {"in the evening", 4, 1080, 1200, 1080},
                                {"in the evening, with rows ahead of it", 4, 1080, 1200, 1020},
                                {"on a Saturday's evening", 5, 1080, 1200, 1080},
                                {"at the usual time, with rows ahead of it", 4, 540, 900, 480}};
constexpr int dates = 15;

constexpr Stamp midnight(int date) { return (native_calendar::native_civil_days(2031, 3, 10) + date) * 1440 * minute; }

// Where the bar of `width` minutes opens that holds `at`. The usual opening of each date begins the count anew.
constexpr int bar_of(int at, int width) {
    const int from = at < opening ? opening - 1440 : opening;
    return from + (at - from) / width * width;
}

struct Row {
    int date, at;  // in minutes of the date
    Stamp opens, closes;
};
// The rows of `length` minutes, which count from the usual opening as well.
std::vector<Row> rows_of(const Scene& scene, int length) {
    std::vector<Row> rows;
    for (int date = 0; date < dates; ++date) {
        const bool special = date == scene.date;
        if (date % 7 > 4 && !special) continue;
        const int opens = special ? scene.opens : opening, closes = special ? scene.closes : closing;
        for (int at = special ? scene.first : opening; at < closes; at += 30) {
            const int begins = bar_of(at, length);
            if (!rows.empty() && rows.back().date == date && rows.back().at == begins) continue;
            rows.push_back({date, begins, midnight(date) + opens * minute, midnight(date) + closes * minute});
        }
    }
    return rows;
}

struct Look {
    Stamp open;
    double close;
    std::vector<Bar> shown;
    Stamp day, day_end;  // time("D") and time_close("D")
    bool begins;         // timeframe.change("D")
};

struct Ask {
    const char* timeframe;
    bool ahead, made;  // with lookahead; by the script while it runs, else it is known before
};
// Those that are known before the run come first.
const std::vector<Ask> asks{{"D", false, false}, {"W", false, false}, {"D", true, false}, {"W", true, false},
                            {"D", false, true}, {"W", false, true}, {"D", true, true}, {"W", true, true}};

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Bar shown{};

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) shown = bar; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Keeps what each chart bar shows, a bar without rows where a request shows nothing.
struct Script final : source::PineStrategyHost {
    std::vector<Bar> shown = std::vector<Bar>(asks.size(), Bar{});
    std::vector<Look> looks;

    Script() { runtime_contexts().enable_history(); }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size() && !asks[i].made; ++i)
            register_security_eval(static_cast<int>(i), asks[i].timeframe, input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || asks[at].ahead) shown[at] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            if (!ask.made) continue;
            const auto handle = service.get_or_create({100 + i, ask.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(ask.timeframe, ask.ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).shown;
        }
        const auto open = bar.timestamp;
        looks.push_back({open, bar.close, shown, pine_time(open, "D", "", "", script_tf_, zone, hours),
                         pine_time_close(open, "D", "", "", script_tf_, zone, hours),
                         !looks.empty() && tf_change(looks.back().open, open, "D", zone, hours)});
    }
};

std::string words(Stamp at) {
    if (is_na(at)) return "na";
    const auto since = at / minute - midnight(0) / minute;
    const auto clock = std::to_string(10000 + since % 1440 / 60 * 100 + since % 60);
    return "day " + std::to_string(since / 1440) + " at " + clock.substr(1);
}

// `length`: of the input's rows, `width`: of the chart's bars, 1440 for a day, in minutes.
bool check(const Scene& scene, int length, int width) {
    const auto rows = rows_of(scene, length);
    std::vector<Bar> input;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (const Row& row : rows) {
        const auto price = static_cast<double>(input.size() + 1);
        input.push_back({price, price, price, price, 1, midnight(row.date) + row.at * minute});
        if (list.empty() || list.back().first != row.opens) list.emplace_back(row.opens, row.closes);
    }
    Script script;
    script.set_syminfo_type("stock");
    script.set_syminfo_timezone(zone);
    script.set_syminfo_session(hours);
    const bool ready = script.set_symbol_calendar(list);
    const bool of_days = width == 1440;
    script.run(input.data(), static_cast<int>(input.size()), std::to_string(length),
               of_days ? "D" : std::to_string(width));
    const std::string name = std::string("a date that the list opens ") + scene.name + ", chart "
        + (of_days ? "D" : std::to_string(width)) + " of " + std::to_string(length);
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.looks.empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run, got " << script.looks.size()
                  << " chart bars, error '" << script.last_error() << "'\n";
        return false;
    }

    // The bars that decide: those of the chart within the day, else the rows. One counts for its date with all
    // of its rows, if one of these trades inside the listed hours.
    const int bar_width = of_days ? length : width;
    struct Part {
        int date, at;
        std::size_t last, held;  // the number of its last row, and how many it holds
        bool counts;
        Stamp opens, closes;
    };
    std::vector<Part> parts;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const Row& row = rows[i];
        const int begins = bar_of(row.at, bar_width);
        if (parts.empty() || parts.back().date != row.date || parts.back().at != begins)
            parts.push_back({row.date, begins, 0, 0, false, row.opens, row.closes});
        parts.back().last = i + 1;
        ++parts.back().held;
        const auto from = input[i].timestamp;
        if (from < row.closes && from + length * minute > row.opens) parts.back().counts = true;
    }
    // The last of the rows that count for the same day or week as those of `part`, and how many these are.
    struct Rows {
        std::size_t last = 0, held = 0;
    };
    const auto rows_with = [&](std::size_t part, bool week) {
        Rows found;
        for (const Part& one : parts) {
            const bool same = week ? one.date / 7 == parts[part].date / 7 : one.date == parts[part].date;
            if (!same || !one.counts) continue;
            found.last = one.last;
            found.held += one.held;
        }
        return found;
    };
    const auto told_rows = [](double last, double held) {
        return "row " + std::to_string(static_cast<std::size_t>(last)) + " as the last of "
            + std::to_string(static_cast<std::size_t>(held));
    };

    bool ok = true;
    const auto fail = [&](const Look& look, const std::string& what, const std::string& want, const std::string& got) {
        std::cerr << "FAIL [" << name << "] " << what << ", on the chart bar of " << words(look.open) << ": expected "
                  << want << ", got " << got << '\n';
        ok = false;
    };
    if (of_days) {
        // Each date has its bar, with the last of its rows.
        std::vector<std::size_t> closes;
        for (std::size_t i = 0; i < parts.size(); ++i)
            if (parts[i].counts && rows_with(i, false).last == parts[i].last) closes.push_back(parts[i].last);
        for (std::size_t i = 0; i < std::max(closes.size(), script.looks.size()); ++i) {
            const auto want = i < closes.size() ? std::to_string(closes[i]) : "no more bars";
            const auto got = i < script.looks.size()
                ? std::to_string(static_cast<std::size_t>(script.looks[i].close)) : "no more bars";
            if (want == got) continue;
            fail(script.looks[std::min(i, script.looks.size() - 1)], "the chart's own close", want, got);
            break;
        }
        return ok;
    }
    if (script.looks.size() != parts.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << parts.size() << " chart bars, got "
                  << script.looks.size() << '\n';
        return false;
    }
    std::vector<Rows> expected(asks.size());
    std::vector<bool> told(asks.size() + 3, false);
    int before = -1;  // the date of the last bar that has an opening
    const auto last_date = parts.back().date;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const Part& part = parts[i];
        const Look& look = script.looks[i];
        // What the last week and the last day bring depends on rows that aren't there.
        if (part.date / 7 == last_date / 7) break;
        for (std::size_t request = 0; request < asks.size(); ++request) {
            const Ask& ask = asks[request];
            const auto period = rows_with(i, std::string(ask.timeframe) == "W");
            // Without lookahead it comes with the last bar that counts for it.
            if (part.counts && (ask.ahead || period.last == part.last)) expected[request] = period;
            const auto want = told_rows(static_cast<double>(expected[request].last),
                                        static_cast<double>(expected[request].held));
            const auto got = told_rows(look.shown[request].close, look.shown[request].volume);
            if (told[request] || want == got) continue;
            fail(look, std::string(ask.timeframe) + (ask.ahead ? " with lookahead" : "")
                     + (ask.made ? ", made while it runs" : ""), want, got);
            told[request] = true;
        }
        // A bar that opens ahead of the listed hours, but in the usual ones, has the opening and the close of these.
        const bool listed = look.open >= part.opens && look.open < part.closes;
        const bool usual = part.date % 7 < 5 && part.at >= opening && part.at < closing;
        const bool has_day = part.counts && (listed || usual);
        const auto day = !has_day ? na<Stamp>() : listed ? part.opens : midnight(part.date) + opening * minute;
        const auto day_end = !has_day ? na<Stamp>() : listed ? part.closes : midnight(part.date) + closing * minute;
        const auto same = [&](std::size_t which, const char* what, const std::string& want, const std::string& got) {
            if (want == got || told[asks.size() + which]) return;
            fail(look, what, want, got);
            told[asks.size() + which] = true;
        };
        same(0, "time(\"D\")", words(day), words(look.day));
        same(1, "time_close(\"D\")", words(day_end), words(look.day_end));
        const bool begins = i > 0 && has_day && part.date != before;
        same(2, "timeframe.change(\"D\")", begins ? "true" : "false", look.begins ? "true" : "false");
        if (has_day) before = part.date;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Scene& scene : scenes) {
        // The count begins anew inside a bar of seven hours.
        for (const int width : {30, 60, 120, 240, 420, 1440}) ok &= check(scene, 30, width);
        for (const int width : {240, 1440}) ok &= check(scene, 240, width);
    }
    return ok ? 0 : 1;
}
