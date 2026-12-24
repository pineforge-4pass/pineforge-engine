#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// An array of another symbol holds the bars that close in the chart bar (docs/pages/mtf.md: "A bar belongs
// to the chart bar in which it closes, even if it opens earlier."). A week or a month that begins with a day
// off opens on its first day that trades, as its `time` shows. The other symbol can trade on that day off.
// Its bar has closed before the chart bar opens and is no element, however the chart's bars came in, and
// also where the script makes the request while it runs. The dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day_length = 1440 * minute;
constexpr Stamp monday = 1'736'121'600'000;  // 6 January 2025, 0:00 UTC, day 0
constexpr int opens = 570, closes = 960;     // 09:30 and 16:00, in minutes
constexpr int last_day = 53;                 // 28 February, a Friday

constexpr Stamp at(int day, int minutes) { return monday + day * day_length + minutes * minute; }
constexpr bool weekday(int day) { return ((day % 7) + 7) % 7 < 5; }
// Two Mondays are off for the chart's symbol: 13 January, and 3 February, with which that month would open.
constexpr bool off(int day) { return day == 7 || day == 28; }
constexpr int week_of(int day) { return (day + 7) / 7; }
constexpr int month_of(int day) { return day < 26 ? 1 : 2; }

enum Way { joined, own, handed_in };
constexpr const char* way_names[]{"joined from rows of 30 minutes", "its own bars", "its own bars beside rows"};

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::string value;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool complete) {
            if (complete) value += std::to_string(static_cast<int>(bar.close)) + ' ';
        }, [&] { value.clear(); });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Host final : source::PineStrategyHost {
    struct Read {
        Stamp time;
        std::string written, made;
    };
    std::vector<Read> reads;
    std::string elements;

    Host() {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600:23456");
        set_syminfo_string("tickerid", "TEST:A");
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_lower_tf_eval(0, std::string("TEST:B"), std::string("D"), input_tf_);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) elements += std::to_string(static_cast<int>(bar.close)) + ' ';
    }
    void clear_security(int) override { elements.clear(); }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({1, "D", service.active_context()}, [&] {
            return std::make_unique<Made>(
                make_runtime_security_cursor("TEST:B", std::string("D"), false, false, true));
        });
        service.advance(handle, runtime_security_frontier());
        reads.push_back({bar.timestamp, elements, dynamic_cast<Made&>(service.published(handle)).value});
        elements.clear();
    }
};

int count(const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); }

bool check(const std::string& chart, Way way, bool by_list) {
    std::vector<Bar> rows, bars, others;
    std::vector<Stamp> other_closes;
    std::vector<std::string> want;
    std::vector<std::pair<Stamp, Stamp>> list;
    const auto period = [&](int day) { return chart == "1W" ? week_of(day) : month_of(day); };
    std::optional<int> open;  // the period of the last chart bar
    // The data begin with a whole period: on Monday, or on 1 January.
    for (int day = chart == "1W" ? 0 : -5; day <= last_day; ++day) {
        if (!weekday(day)) continue;
        const double price = day;  // the first ones of the month are negative
        others.push_back({price, price, price, price, 1, at(day, opens)});
        other_closes.push_back(at(day, closes));
        if (!off(day)) {
            list.emplace_back(at(day, opens), at(day, closes));
            for (int time = opens; time < closes; time += 30) rows.push_back({100, 100, 100, 100, 1, at(day, time)});
            if (open != period(day)) {
                open = period(day);
                bars.push_back({100, 100, 100, 100, 1, at(day, opens)});
                want.emplace_back();
            }
        }
        if (open == period(day)) want.back() += std::to_string(day) + ' ';
    }
    Host host;
    bool ok = host.set_symbol_feed("TEST:B", "D", others.data(), other_closes.data(), count(others));
    if (by_list) ok = ok && host.set_symbol_calendar(list);
    else ok = ok && host.add_session_holiday(20250113) && host.add_session_holiday(20250203);
    if (way == handed_in) ok = ok && host.set_chart_bars(bars.data(), count(bars));
    if (ok && way == own) host.run(bars.data(), count(bars), chart, chart);
    else if (ok) host.run(rows.data(), count(rows), "30", chart);
    const std::string name = "[" + chart + ", " + way_names[way] + ", days off told by "
        + (by_list ? "the list of all trading days" : "their dates") + "]";
    if (!ok || !host.last_error().empty() || host.reads.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << bars.size() << " bars without an error, got "
                  << host.reads.size() << ", '" << host.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const auto& got = host.reads[i];
        if (got.time == bars[i].timestamp && got.written == want[i] && got.made == want[i]) continue;
        ok = false;
        std::cerr << "FAIL " << name << " bar " << i << ": expected the days " << want[i] << "at " << bars[i].timestamp
                  << ", got " << got.written << "written and " << got.made << "made, at " << got.time << '\n';
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* chart : {"1W", "1M"})
        for (const Way way : {joined, own, handed_in})
            for (const bool by_list : {false, true}) ok &= check(chart, way, by_list);
    return ok ? 0 : 1;
}
