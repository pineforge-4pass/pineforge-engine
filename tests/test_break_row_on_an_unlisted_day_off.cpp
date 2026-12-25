#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// With the hours 1500-0500,0845-1345 the night in front of a day off that nobody lists counts for the next date that
// trades by day. That was recorded on TradingView (tests/test_night_before_an_unlisted_day_off.cpp). The day off can
// have a single row all the same, one that opens in the break and goes on into the time of the day part. It lies
// between that night and that date, so it belongs to the same trading day and opens none. A Monday's would open on
// Sunday's afternoon, when this market never trades.
//
// The dates and the prices are made up: each row trades at its number.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr const char* zone = "Etc/GMT-8";  // always eight hours ahead of UTC
constexpr Stamp april(int day) { return native_calendar::native_civil_days(2030, 4, day); }
constexpr Stamp local(Stamp date, int minutes) { return ((date * 24 - 8) * 60 + minutes) * minute; }
constexpr Stamp first = april(1), last = april(26);  // a Monday and a Friday
static_assert((first + 3) % 7 == 0 && (last + 3) % 7 == 4);

constexpr int night_opens = 900, night_ends = 1740, in_break = 480, day_opens = 525, day_ends = 825;

// One bar of a day: where it opens, and its first and its last price.
struct Day {
    Stamp opens = 0;
    double open = 0, close = 0;

    bool operator==(const Day& other) const {
        return opens == other.opens && open == other.open && close == other.close;
    }
};
std::string text(const Day& day) {
    if (!day.opens) return "none";
    const auto hour = (day.opens / minute + 8 * 60) / 60;
    return "April " + std::to_string(hour / 24 - april(0)) + " at " + std::to_string(hour % 24) + ", "
        + std::to_string(static_cast<int>(day.open)) + " to " + std::to_string(static_cast<int>(day.close));
}

struct Ask {
    bool ahead, made;  // with lookahead; by the script while it runs, else it is known before
};
constexpr Ask asks[]{{false, false}, {true, false}, {false, true}, {true, true}};  // those known before come first
constexpr std::size_t requests = std::size(asks);

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    Day shown;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete || cursor.lookahead_on) shown = {bar.timestamp, bar.open, bar.close};
        }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<Day> shown = std::vector<Day>(requests);
    std::vector<std::vector<Day>> reads;  // by chart bar

    explicit Script(const char* hours) {
        set_syminfo_type("futures");
        set_syminfo_timezone(zone);
        set_syminfo_session(hours);
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < requests && !asks[i].made; ++i)
            register_security_eval(static_cast<int>(i), "D", input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || asks[at].ahead) shown[at] = {bar.timestamp, bar.open, bar.close};
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < requests; ++i) {
            if (!asks[i].made) continue;
            const auto handle = service.get_or_create({100 + i, "D", service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor("D", asks[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).shown;
        }
        reads.push_back(shown);
    }
};

bool check(Stamp day_off, const char* hours, int width) {
    std::vector<Bar> rows;
    std::vector<Stamp> date_of;  // the trading date of each row
    const auto part = [&](Stamp from, int opens, int ends, Stamp date) {
        for (int at = opens; at < ends; at += width) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, local(from, at)});
            date_of.push_back(date);
        }
    };
    Stamp before = first - 3;
    for (Stamp date = first; date <= last; ++date) {
        if ((date + 3) % 7 > 4) continue;
        // The night opens on the trading date before. Nothing trades on the evening of the day off.
        const Stamp counts_for = date == day_off ? date + 1 : date;
        if (before != day_off) part(before, night_opens, night_ends, counts_for);
        if (date == day_off) part(date, in_break, in_break + 1, counts_for);
        else part(date, day_opens, day_ends, date);
        before = date;
    }
    const std::string name = "April " + std::to_string(day_off - april(0)) + " off, " + hours + ", bars of "
        + std::to_string(width);
    Script script(hours);
    script.run(rows.data(), static_cast<int>(rows.size()), std::to_string(width), std::to_string(width));
    if (script.last_run_status() || !script.last_error().empty() || script.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << rows.size() << " chart bars, got "
                  << script.reads.size() << ", error '" << script.last_error() << "'\n";
        return false;
    }

    // The day that holds a row.
    const auto day_with = [&](std::size_t row) {
        auto from = row, to = row;
        while (from > 0 && date_of[from - 1] == date_of[row]) --from;
        while (to + 1 < rows.size() && date_of[to + 1] == date_of[row]) ++to;
        return std::pair(from, to);
    };
    bool ok = true;
    for (std::size_t row = 0; row < rows.size(); ++row) {
        const auto [from, to] = day_with(row);
        const Day running{rows[from].timestamp, rows[from].open, rows[to].close};
        Day over = running;
        if (row != to) {
            over = {};
            if (from) {
                const auto [opens, ends] = day_with(from - 1);
                over = {rows[opens].timestamp, rows[opens].open, rows[ends].close};
            }
        }
        for (std::size_t i = 0; i < requests; ++i) {
            const auto& want = asks[i].ahead ? running : over;
            const auto& got = script.reads[row][i];
            if (got == want) continue;
            std::cerr << "FAIL [" << name << "] \"D\"" << (asks[i].ahead ? " with lookahead" : "")
                      << (asks[i].made ? ", made while it runs" : "") << ", on row " << row + 1 << " for April "
                      << date_of[row] - april(0) << ": expected " << text(want) << ", got " << text(got) << '\n';
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Stamp day_off : {april(15), april(18)})  // a Monday and a Thursday
        for (const char* hours : {"1500-0500,0845-1345:23456", "1500-0500,0845-1345"})
            for (const int width : {60, 240}) ok &= check(day_off, hours, width);
    return ok ? 0 : 1;
}
