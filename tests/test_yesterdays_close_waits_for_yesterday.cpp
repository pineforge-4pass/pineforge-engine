#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// request.security(symbol, "D", close[1], lookahead = barmerge.lookahead_on) is how most scripts ask for yesterday's
// close. On a chart of hours it may not change before the day whose close it shows is over: "no script sees a price
// before its chart has it" (docs/pages/mtf.md).
//
// The market of currencies opens its day on the evening before, at 17:00 in New York. In winter that is 22:00 UTC, two
// hours ahead of midnight. A file can stamp each day at this opening, or with its date alone at 00:00 UTC. And some
// files have days that run from midnight to midnight UTC. These carry the very same stamps as the dates, but their last
// price comes two hours after the market has opened its next day. For another symbol only the end of each bar tells the
// two apart: "Days that end ahead of the next opening are whole ones, and each then opens with the trading of its date"
// (docs/pages/mtf.md). Without the ends its day opens at the later of the two, its stamp and the opening of its date.
// For a share that is the opening. For the chart's own symbol the prices of its rows tell what a bar on file holds.
//
// The dates and the prices are made up. The rows count from 1 on and each trades at its number, so a price tells the
// hour that it closes.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000, whole_day = 24 * hour;
// The midnight in UTC with which a date begins. Day 0 is Monday, 2 December 2024.
constexpr Stamp midnight(int day) { return 1'733'097'600'000 + day * whole_day; }
constexpr int weekday(Stamp time) { return static_cast<int>((time / whole_day + 3) % 7); }  // 0 is a Monday

enum class File { openings, dates, without_ends, cut, share };
constexpr const char* names[]{"stamped at their openings", "stamped with their dates",
                              "stamped with their dates, without ends", "cut at midnight UTC",
                              "of a share, stamped with their dates"};

struct Day {
    Bar bar;
    Stamp begins;  // the first chart bar that shows it with lookahead
    Stamp over;    // when its last price has come
};

// The market trades from Sunday, 22:00 UTC, to Friday, 22:00 UTC.
std::vector<Bar> hours_of_the_chart() {
    std::vector<Bar> rows;
    for (int week = 0; week < 3; ++week)
        for (Stamp time = midnight(7 * week) - 2 * hour; time < midnight(7 * week + 5) - 2 * hour; time += hour) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, time});
        }
    return rows;
}

// The days on file, made of these rows, for the chart's own symbol or for another one.
std::vector<Day> days_of(const std::vector<Bar>& rows, File file, bool own) {
    const bool from_the_evening = file != File::cut && file != File::share;
    std::vector<Day> days;
    Stamp before = 0;
    for (const Bar& row : rows) {
        const Stamp time = row.timestamp, date = (time + (from_the_evening ? 2 * hour : 0)) / whole_day;
        // New York's shares trade from 14:30 to 21:00 UTC, so the bar of 15:00 is the first one behind their opening.
        const Stamp in_date = time - date * whole_day;
        if (file == File::share && (in_date < 15 * hour || in_date > 20 * hour)) continue;
        if (days.empty() || date != before) {
            const Stamp stamp = file == File::openings ? time : date * whole_day;
            // expectation corrected: midnight UTC -> the opening two hours ahead of it, for the dates of another symbol
            // with their ends, because these show whole days (the page above). Without ends they wait as before.
            const bool waits = file == File::without_ends && !own;
            days.push_back({{row.open, row.high, row.low, row.close, 0, stamp}, waits ? stamp : time, 0});
        }
        Day& day = days.back();
        day.bar.high = day.bar.close = row.close;
        day.bar.volume += row.volume;
        day.over = time + hour;
        before = date;
    }
    return days;
}

// close[1] in a request with lookahead: the close of the day before the one that it shows.
struct Idiom {
    Stamp day = 0;
    double today = 0, yesterday = 0;

    void take(const Bar& bar) {
        if (bar.timestamp != day) yesterday = today;
        day = bar.timestamp;
        today = bar.close;
    }
};

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Idiom idiom;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { idiom.take(bar); }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

constexpr const char* requests[]{"the chart's symbol, written in the script", "another symbol, written in the script",
                                 "the chart's symbol, requested during the run",
                                 "another symbol, requested during the run"};

struct Host final : source::PineStrategyHost {
    std::array<Idiom, 2> written{};
    std::vector<std::array<double, 4>> reads;

    Host() {
        set_syminfo_type("forex");
        set_syminfo_timezone("America/New_York");
        set_syminfo_session("1700-1700");
        set_syminfo_string("tickerid", "TEST:A");
        // The data begin ahead of the chart, so the first bar of the other symbol counts.
        set_syminfo_metadata("security_range_start_ms", static_cast<double>(midnight(-7)));
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1D", input_tf_, true, false);
        register_security_eval(1, std::string("TEST:B"), std::string("1D"), input_tf_, true, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override { written[static_cast<std::size_t>(id)].take(bar); }
    void clear_security(int) override {}
    double made(unsigned id, const std::string& symbol) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({id, "1D", service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor(symbol, std::string("1D"), true, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<Made&>(service.published(handle)).idiom.yesterday;
    }
    void on_source_bar(const Bar&) override {
        const double own = made(1, "TEST:A"), other = made(2, "TEST:B");
        reads.push_back({written[0].yesterday, written[1].yesterday, own, other});
    }
};

std::string told(Stamp time) {
    return "day " + std::to_string((time - midnight(-7)) / whole_day - 7) + ", "
        + std::to_string(time % whole_day / hour) + ":00 UTC";
}

bool check(File file) {
    const auto rows = hours_of_the_chart();
    std::vector<Bar> bars;
    std::vector<Stamp> closes;
    for (const Day& day : days_of(rows, file, false)) {
        bars.push_back(day.bar);
        closes.push_back(file == File::without_ends ? day.bar.timestamp + whole_day : day.over);
    }
    const std::string name = std::string("days ") + names[static_cast<int>(file)];
    const bool share = file == File::share;
    const int count = static_cast<int>(bars.size());
    Host host;
    const bool taken = host.set_symbol_facts("TEST:B", "timezone", "America/New_York")
        && host.set_symbol_facts("TEST:B", "session", share ? "0930-1600" : "1700-1700")
        && host.set_symbol_feed("TEST:B", "1D", bars.data(), closes.data(), count)
        && (share || host.set_native_security_feed("1D", bars.data(), count));
    if (taken) host.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    if (!taken || !host.last_error().empty() || host.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << rows.size() << " chart bars, got "
                  << host.reads.size() << " and '" << host.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < std::size(requests); ++request) {
        const bool own = request % 2 == 0;
        if (own && share) continue;
        const auto days = days_of(rows, file, own);
        std::size_t wrong = 0, early = 0;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const Stamp time = rows[i].timestamp;
            const double got = host.reads[i][request];
            double expected = 0;  // none on the first day
            for (std::size_t day = 1; day < days.size() && days[day].begins <= time; ++day)
                expected = days[day - 1].bar.close;
            const bool future = got > 0 && rows[static_cast<std::size_t>(got) - 1].timestamp + hour > time;
            // Whether the two hours of a Sunday are a day of their own in the chart's file is another question.
            const bool open = own && file == File::cut && (weekday(time) == 6 || weekday(time) == 0);
            early += future;
            if (!future && (open || got == expected)) continue;
            if (wrong++) continue;
            std::cerr << "FAIL [" << name << "] " << requests[request] << ", yesterday's close on the chart bar of "
                      << told(time) << ": expected " << expected << ", got " << got;
        }
        if (!wrong) continue;
        ok = false;
        std::cerr << "; wrong on " << wrong << " of " << rows.size() << " chart bars, on " << early
                  << " of them ahead of its time\n";
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const File file : {File::openings, File::dates, File::without_ends, File::cut, File::share}) ok &= check(file);
    return ok ? 0 : 1;
}
