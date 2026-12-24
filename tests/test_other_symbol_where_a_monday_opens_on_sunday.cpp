#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Hours with a night apart from the day that name their days open a Monday on Friday's evening. A market can open it on
// Sunday's all the same, and then the bars of its days are stamped there. A chart of weeks or months that the run joins
// from such days ends with its last date like any other one: "A chart bar of days, weeks or months ends with its last
// day" (docs/pages/mtf.md), and time_close shows that close. Nothing trades on the Saturday between the two evenings,
// so no such bar ends with that one, and another symbol is shown up to the end of the week. It is the same whether
// nothing is told or the days off and the early closes are, by their dates or by the list of all trading days, whether
// the request is known before the run or made by the script while it runs, and in an array.
//
// One other symbol trades around the clock, in bars of an hour. The other one has days: its bar of a date closes with
// the chart's own. The hours, the dates and the prices are made up. The clock is UTC.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, hour = 60 * minute;
// Day 0 is Monday, 6 January 2025, and day 26 the first of February.
constexpr Stamp at(int day, int minutes) { return 1'736'121'600'000 + day * 24 * hour + minutes * minute; }
constexpr char hours[] = "1900-0745,0830-1320:23456", short_hours[] = "1900-0745,0830-1120";
constexpr int off[]{9, 18, 25}, early[]{2, 11};

enum class Told { nothing, dates, list };

template<std::size_t n>
bool among(const int (&dates)[n], int date) {
    return std::find(std::begin(dates), std::end(dates), date) != std::end(dates);
}
// A run that hears of nothing has no such day either.
bool trades(Told told, int date) { return (date + 7) % 7 < 5 && (told == Told::nothing || !among(off, date)); }
Stamp opening(int date) { return at(date - 1, 19 * 60); }
Stamp close(Told told, int date) {
    return at(date, told != Told::nothing && among(early, date) ? 11 * 60 + 20 : 13 * 60 + 20);
}

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Stamp opened = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) opened = bar.timestamp; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Host final : source::PineStrategyHost {
    struct Read {
        Stamp closes, known, made, element, date;
    };
    std::vector<Read> reads;
    Stamp known = 0, element = 0, date = 0;

    Host() {
        set_syminfo_type("futures");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_string("tickerid", "TEST:A");
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string("TEST:B"), std::string("60"), input_tf_, false, false, false);
        register_security_lower_tf_eval(1, std::string("TEST:B"), std::string("60"), input_tf_);
        register_security_eval(2, std::string("TEST:C"), std::string("1D"), input_tf_, false, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) (id == 0 ? known : id == 1 ? element : date) = bar.timestamp;
    }
    void clear_security(int) override {}
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "60", service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor(std::string("TEST:B"), std::string("60"), false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        const auto made = dynamic_cast<Made&>(service.published(handle)).opened;
        reads.push_back({chart_time_close(), known, made, element, date});
    }
};

// `last` are the last dates that trade in each chart bar.
bool check(const char* chart, Told told, int first, const std::vector<int>& last) {
    const std::string name = std::string("[") + chart + ", " + (told == Told::nothing ? "nothing told"
        : told == Told::dates ? "told by single dates" : "told by the list") + "]";
    std::vector<Bar> rows, others, days;
    std::vector<Stamp> other_closes, day_closes;
    SessionDates listed;
    for (int date = first - 7; date <= last.back() + 14; ++date) {
        if (!trades(told, date)) continue;
        if (first <= date && date <= last.back()) rows.push_back({1, 1, 1, 1, 1, opening(date)});
        days.push_back({1, 1, 1, 1, 1, opening(date)});
        day_closes.push_back(close(told, date));
        listed.emplace_back(opening(date), close(told, date));
    }
    for (Stamp time = at(first - 7, 0); time < at(last.back() + 2, 0); time += hour) {
        others.push_back({1, 1, 1, 1, 1, time});
        other_closes.push_back(time + hour);
    }
    Host host;
    bool taken = told != Told::list || host.set_symbol_calendar(listed);
    if (told == Told::dates) {
        for (const int date : off) taken = taken && host.add_session_holiday(20250106 + date);
        for (const int date : early) taken = taken && host.add_session_correction(20250106 + date, short_hours);
    }
    taken = taken
        && host.set_symbol_feed("TEST:B", "60", others.data(), other_closes.data(), static_cast<int>(others.size()))
        && host.set_symbol_feed("TEST:C", "1D", days.data(), day_closes.data(), static_cast<int>(days.size()));
    if (taken) host.run(rows.data(), static_cast<int>(rows.size()), "1D", chart);
    if (!taken || !host.last_error().empty() || host.reads.size() != last.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << last.size() << " chart bars, got " << host.reads.size()
                  << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    const auto written = [](Stamp time) {
        const auto minutes = (time - at(-28, 0)) / minute;
        return "day " + std::to_string(minutes / 1440 - 28) + ", " + std::to_string(minutes % 1440 / 60) + ':'
            + std::to_string(minutes % 60);
    };
    for (std::size_t i = 0; i < last.size(); ++i) {
        const auto& read = host.reads[i];
        const auto closes = close(told, last[i]);
        const auto compare = [&](const char* what, Stamp got, Stamp expected) {
            if (got == expected) return;
            ok = false;
            std::cerr << "FAIL " << name << " chart bar up to day " << last[i] << ", " << what << ": expected "
                      << written(expected) << ", got " << written(got) << '\n';
        };
        // The last bar of an hour that has closed by then.
        const auto hourly = closes / hour * hour - hour;
        compare("time_close", read.closes, closes);
        compare("the last hour", read.known, hourly);
        compare("the last hour, requested during the run", read.made, hourly);
        compare("the last element", read.element, hourly);
        compare("the last day", read.date, opening(last[i]));
    }
    return ok;
}
}  // namespace

int main() {
    // Day 9 is off inside a week, day 18 at the end of one, and day 25 at the end of a week and of January.
    bool ok = check("1W", Told::nothing, 0, {4, 11, 18, 25, 32});
    ok &= check("1M", Told::nothing, -4, {25, 53});
    for (const Told told : {Told::dates, Told::list}) {
        ok &= check("1W", told, 0, {4, 11, 17, 24, 32});
        ok &= check("1M", told, -4, {24, 53});
    }
    return ok ? 0 : 1;
}
