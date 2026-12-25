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

// The list of all trading days can open a date at another time than the hours do. The bars of a chart that the run
// joins from shorter ones "count from the usual opening on it", and with this list alone they "follow the usual hours"
// (docs/pages/timeframes.md). So the last one of a date ends with the usual close. Without lookahead a bar of another
// symbol shows on the chart bar that reaches its end (docs/pages/mtf.md), and that end is the same with the list as
// without it. The other symbol trades round the clock, and with the list its next bar was there too early.
//
// The dates open late or early, by themselves or together with the next one, for which they trade as days off. Then the
// listed day goes on behind their close. The k-th bar of the other symbol closes at k. The dates and the hours are made
// up.
//
// The chart's own bars count from the opening of such a date itself. The hourly one from 9:45 ends at 10:45, as its
// time_close says: "the end of the bar's last trading" (docs/pages/mtf.md). So it shows the other symbol's bar that
// closes at 10:45. By the usual hours it showed the one of 10:00.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 15, asked = 60;  // of a row and of a bar of the other symbol, in minutes
constexpr int all_dates = 19;

constexpr Stamp instant(int date, int at) {  // date 0 is Monday, 3 March 2031
    return ((native_calendar::native_civil_days(2031, 3, 3) + date) * 1440 + at) * minute;
}

// A part of a date in which it trades, in minutes of the date. The night's lie before it.
struct Part {
    int from, until;
};
struct Market {
    const char* hours;
    std::vector<Part> usual;
    int late, early;  // two other openings
};
const std::vector<Market> markets{{"0900-1500:23456", {{540, 900}}, 585, 465},
                                  {"0900-1130U1230-1500:23456", {{540, 690}, {750, 900}}, 585, 465},
                                  {"1500-0500,0845-1345:23456", {{-540, 300}, {525, 825}}, -495, -585},
                                  {"1500-0500U0845-1345:23456", {{-540, 300}, {525, 825}}, -495, -585}};

struct Read {
    Stamp time;
    double known, made;  // by the script while it runs
};

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double value = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) { if (complete) value = bar.close; }, [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    const std::string other;  // the timeframe of the other symbol's bars
    std::vector<Read> reads;
    double shown = 0;

    Script(const char* hours, int minutes) : other(std::to_string(minutes)) {
        runtime_contexts().enable_history();
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
        set_syminfo_string("tickerid", "TEST:A");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, std::string("TEST:B"), other, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override { if (complete) shown = bar.close; }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, other, service.active_context()}, [&] {
            return std::make_unique<Made>(make_runtime_security_cursor("TEST:B", other, false, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        reads.push_back({bar.timestamp, shown, dynamic_cast<Made&>(service.published(handle)).value});
    }
};

bool check(const Market& market, const std::string& chart) {
    std::vector<Bar> rows, others;
    std::vector<Stamp> closes;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (int date = 0; date < all_dates; ++date) {
        if (date % 7 > 4) continue;
        const bool late = date == 2 || date == 10, early = date == 4 || date == 15;
        const int opens = late ? market.late : early ? market.early : market.usual.front().from;
        for (const Part& part : market.usual)
            for (int at = &part == &market.usual.front() ? opens : part.from; at < part.until; at += length)
                rows.push_back({100, 100, 100, 100, 1, instant(date, at)});
        // Three dates are off and trade for the next one: one opens as usual, one late and one early.
        const Stamp ends = instant(date, market.usual.back().until);
        if (date == 9 || date == 11 || date == 16) list.back().second = ends;
        else list.emplace_back(instant(date, opens), ends);
    }
    for (int at = -1440; at < (all_dates + 1) * 1440; at += asked) {
        const auto price = static_cast<double>(others.size() + 1);
        others.push_back({price, price, price, price, 1, instant(0, at)});
        closes.push_back(instant(0, at + asked));
    }
    Script plain(market.hours, asked), listed(market.hours, asked);
    const std::string name = std::string("hours ") + market.hours + ", chart " + chart;
    for (Script* script : {&plain, &listed}) {
        bool ready = script == &plain || script->set_symbol_calendar(list);
        ready = script->set_symbol_feed("TEST:B", std::to_string(asked), others.data(), closes.data(),
                                        static_cast<int>(others.size())) && ready;
        script->run(rows.data(), static_cast<int>(rows.size()), std::to_string(length), chart);
        if (ready && !script->last_run_status() && script->last_error().empty() && !script->reads.empty()) continue;
        std::cerr << "NOT COMPARED [" << name << "]: expected a run, got " << script->reads.size()
                  << " chart bars, error '" << script->last_error() << "'\n";
        return false;
    }
    if (plain.reads.size() != listed.reads.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << plain.reads.size() << " chart bars, got "
                  << listed.reads.size() << '\n';
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < plain.reads.size(); ++i) {
        const Read &want = plain.reads[i], &got = listed.reads[i];
        if (want.time == got.time && want.known == got.known && want.made == got.made) continue;
        std::cerr << "FAIL [" << name << "] chart bar " << i << ", " << (want.time - instant(0, 0)) / minute
                  << " minutes behind the first date's midnight: expected, as without the list, bar " << want.known
                  << " known before the run and " << want.made << " made while it runs, got " << got.known << " and "
                  << got.made << (want.time == got.time ? "" : " at another time") << '\n';
        ok = false;
    }
    return ok;
}

// The chart's own bars, each `width` minutes long, over five dates of the first market. The other symbol's bars are
// those of a quarter of an hour here.
bool own_bars_end_as_they_say(int width) {
    std::vector<Bar> rows, others;
    std::vector<Stamp> closes;
    std::vector<std::pair<Stamp, Stamp>> list;
    std::vector<double> want;
    const Market& market = markets.front();
    const Part& usual = market.usual.front();
    for (int date = 0; date < 5; ++date) {
        const int opens = date == 2 ? market.late : date == 4 ? market.early : usual.from;
        for (int at = opens; at < usual.until; at += width) {
            rows.push_back({100, 100, 100, 100, 1, instant(date, at)});
            want.push_back((date * 1440 + std::min(at + width, usual.until)) / length);
        }
        list.emplace_back(instant(date, opens), instant(date, usual.until));
    }
    for (int at = 0; at < 5 * 1440; at += length) {
        const auto price = static_cast<double>(others.size() + 1);
        others.push_back({price, price, price, price, 1, instant(0, at)});
        closes.push_back(instant(0, at + length));
    }
    Script script(market.hours, length);
    const auto chart = std::to_string(width);
    const bool ready = script.set_symbol_calendar(list)
        && script.set_symbol_feed("TEST:B", script.other, others.data(), closes.data(),
                                  static_cast<int>(others.size()));
    if (ready) script.run(rows.data(), static_cast<int>(rows.size()), chart, chart);
    if (!ready || !script.last_error().empty() || script.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED [own bars of " << chart << " minutes]: expected " << rows.size()
                  << " chart bars, got " << script.reads.size() << ", error '" << script.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const Read& got = script.reads[i];
        if (got.known == want[i] && got.made == want[i]) continue;
        std::cerr << "FAIL [own bars of " << chart << " minutes] the one from minute "
                  << (rows[i].timestamp - instant(0, 0)) / minute % 1440 << " of its date: expected bar " << want[i]
                  << ", got " << got.known << " known before the run and " << got.made << " made while it runs\n";
        ok = false;
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Market& market : markets)
        for (const char* chart : {"60", "120", "240"}) ok &= check(market, chart);
    for (const int width : {60, 120, 240}) ok &= own_bars_end_as_they_say(width);
    return ok ? 0 : 1;
}
