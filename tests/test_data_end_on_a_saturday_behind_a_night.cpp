#include <pineforge/native_calendar.hpp>
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// With a night apart from the day a Saturday that trades without a word to the run goes on into Monday's day. Where the
// data end with it no bar shows that day yet. "If the days ahead of the last Saturday were off without a word to the
// run, the night in front of them counts by the hours for the first of these. So with lookahead a requested week or
// month can show the last prices of such data too early, and the run warns of it (`bars_on_unnamed_day`): let the data
// go on up to the next trading day, and nothing is open any more" (docs/pages/mtf.md). So it is where "the file's last
// bar is stamped on Friday's evening" and "nothing says yet whose bar it is" (the same page). The run is silent without
// lookahead, for two weeks that hold the Saturday and the Monday, where Friday has traded, where the run was told of
// the day off, and where the file goes on behind the data. Where the data go on, each bar looks ahead to the end of
// its own weeks or month and no further. The dates are made up: the Saturday is 30 November 2030.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr Stamp first_date = on(10, 28), friday = on(11, 29), saturday = on(11, 30), monday = on(12, 2);
constexpr int friday_by_name = 20301129;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

// All times are minutes from midnight, eight hours ahead of UTC.
constexpr int opens = 900, night_ends = 300, day_opens = 525, closes = 825;
constexpr Stamp at(Stamp date, int minutes) { return (date * 1440 - 480 + minutes) * 60'000; }

enum class Told { nothing, day_off, days_up_to_friday_evening, days_behind_the_data };
struct Scene {
    const char* name;
    bool friday_trades;
    bool goes_on;  // the data have the Monday, too
    Told told;
    bool open;     // nothing tells for which week and month the last bars count
};
constexpr Scene scenes[]{
    {"Friday off without a word", false, false, Told::nothing, true},
    {"Friday off without a word, and the data go on", false, true, Told::nothing, false},
    {"Friday off, and the run was told", false, false, Told::day_off, false},
    {"Friday has traded", true, false, Told::nothing, false},
    {"the exchange's last day stamped on Friday's evening", true, false, Told::days_up_to_friday_evening, true},
    {"the exchange's days go on behind the data", true, false, Told::days_behind_the_data, false}};

// What a compiled script builds for a request that is made while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double price = none;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { price = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

// Asks for one timeframe, in its text or while it runs.
struct Script final : source::PineStrategyHost {
    std::vector<double> looks;  // what the request shows on each chart bar

    Script(const char* hours, std::string timeframe, bool ahead, bool as_it_runs)
        : timeframe_(std::move(timeframe)), ahead_(ahead), as_it_runs_(as_it_runs) {
        set_syminfo_timezone("Etc/GMT-8");
        set_syminfo_session(hours);
        set_syminfo_type("futures");
        runtime_contexts().enable_history();
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (!as_it_runs_) register_security_eval(0, timeframe_, input_tf_, ahead_, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        price_ = bar.close;
        if (current_request_delivery(id).eligible) selected_ = price_;
    }
    double in_text() {
        return current_request_read(0).action == source::PineRequestReadAction::Selected ? selected_ : price_;
    }
    double made() {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({std::uint64_t{1}, timeframe_, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(timeframe_, ahead_, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Made&>(service.published(handle)).price;
    }
    void on_source_bar(const Bar&) override { looks.push_back(as_it_runs_ ? made() : in_text()); }

    const std::string timeframe_;
    const bool ahead_, as_it_runs_;
    double price_ = none, selected_ = none;
};

struct Files {
    std::vector<Bar> rows, days;
    std::vector<Stamp> dates;  // the date for which each row counts
};
Files files(const Scene& scene) {
    Files made;
    Stamp before = first_date - 3;  // the last date that traded by day
    double price = 0;
    for (Stamp date = first_date; date <= (scene.goes_on ? monday : saturday); ++date) {
        const auto weekday = (date - first_date) % 7;  // from Monday, 0
        if (weekday == 6 || (weekday == 5 && date != saturday) || (date == friday && !scene.friday_trades)) continue;
        const Stamp night = std::exchange(before, date);
        // The Saturday goes on into the Monday, which has a night of its own only behind it.
        const Stamp opening = date == monday ? at(date, day_opens) : at(night, opens);
        made.days.push_back({price + 1, price + 1, price + 1, price + 1, 1, opening});
        const auto trade = [&](Stamp stamp) {
            ++price;
            made.rows.push_back({price, price, price, price, 1, stamp});
            made.dates.push_back(date == saturday ? monday : date);
            made.days.back().high = made.days.back().close = price;
        };
        for (int minutes = opens; date != monday && minutes < 1440 + night_ends; minutes += 60)
            trade(at(night, minutes));
        for (int minutes = day_opens; minutes < closes; minutes += 60) trade(at(date, minutes));
    }
    if (scene.told == Told::days_behind_the_data)
        made.days.push_back({price + 1, price + 1, price + 1, price + 1, 1, at(monday, opens)});
    return made;
}

// The week, the pair of weeks or the month of a date, as a number that grows. Pairs are counted from the first Monday
// of the year on, so the first date begins one, and the last week, behind the Saturday, ends one.
Stamp period_of(const std::string& timeframe, Stamp date) {
    if (timeframe == "M") return native_calendar::native_civil_date(date).month;
    constexpr Stamp first_monday = on(1, 7);
    return (date - first_monday) / 7 / (timeframe == "W" ? 1 : 2);
}

// Whether each bar, with lookahead, shows the last price of the period for which it counts. October began ahead of the
// data, so nothing is known of it.
bool looks_to_its_end(const std::string& name, const Files& given, const char* timeframe,
                      const std::vector<double>& looks) {
    double end = none;
    for (std::size_t i = given.rows.size(); i-- > 0;) {
        const auto period = period_of(timeframe, given.dates[i]);
        if (period == period_of(timeframe, first_date - 1)) break;
        if (i + 1 == given.rows.size() || period != period_of(timeframe, given.dates[i + 1])) end = given.rows[i].close;
        if (i < looks.size() && looks[i] == end) continue;
        std::cerr << "FAIL " << name << ": expected " << end << " on bar " << i + 1 << ", got "
                  << (i < looks.size() ? std::to_string(looks[i]) : "no bar") << '\n';
        return false;
    }
    return true;
}

bool check(const char* hours, const Scene& scene, const char* timeframe, bool ahead, bool as_it_runs) {
    const auto name = std::string("[") + hours + ", " + scene.name + "] \"" + timeframe + '"'
        + (ahead ? " with lookahead" : "") + (as_it_runs ? ", made while it runs" : "");
    const auto given = files(scene);
    Script script(hours, timeframe, ahead, as_it_runs);
    const bool days = scene.told == Told::days_up_to_friday_evening || scene.told == Told::days_behind_the_data;
    const bool taken = scene.told == Told::day_off ? script.add_session_holiday(friday_by_name)
        : !days || script.set_native_security_feed("1D", given.days.data(), static_cast<int>(given.days.size()));
    if (taken) script.run(given.rows.data(), static_cast<int>(given.rows.size()), "60", "60");
    if (!taken || !script.last_error().empty()) {
        std::cerr << "NOT PLAYED " << name << ": '" << script.last_error() << "'\n";
        return false;
    }
    // The weeks of the Friday and of the Monday are one pair of weeks. The two dates lie in two months.
    const bool warns = scene.open && ahead && std::string(timeframe) != "2W";
    const std::string said = strategy_get_run_warnings(static_cast<BacktestEngine*>(&script));
    const bool rings = said.find("\"first_day\":\"2030-11-30\",\"hint\":\"the data end on this date") != said.npos;
    const bool right = !scene.goes_on || !ahead || looks_to_its_end(name, given, timeframe, script.looks);
    if (rings == warns) return right;
    std::cerr << "FAIL " << name << ": expected " << (warns ? "a warning about the end of the data" : "no such warning")
              << ", got " << said << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* const hours : {"1500-0500,0845-1345", "1500-0500,0845-1345:23456"})
        for (const Scene& scene : scenes)
            for (const char* const timeframe : {"W", "2W", "M"})
                for (const bool ahead : {false, true})
                    for (const bool as_it_runs : {false, true})
                        ok = check(hours, scene, timeframe, ahead, as_it_runs) && ok;
    return ok ? 0 : 1;
}
