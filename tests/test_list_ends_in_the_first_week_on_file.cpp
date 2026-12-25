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

// Beside the exchange's own daily bars a requested week has the prices of these days: it closes with the last of them.
// "Dates after the last listed day have the usual hours" (docs/pages/timeframes.md), so the list of all trading days
// can end inside a week and the week goes on. It is one week, too, where the exchange's file begins inside it, behind
// its first listed day. So with lookahead it shows Friday's close from its first bar on, and not that of the last
// listed day. The same goes for two weeks and for a month.
//
// The k-th row trades at k, and the exchange closes each day a quarter above its last row. The dates are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp hour = 3'600'000;
constexpr double quarter = 0.25;
constexpr Stamp on(int year, int month, int day) { return native_calendar::native_civil_days(year, month, day); }
constexpr bool trades(Stamp date) { return (date + 3) % 7 < 5; }

// The rows and the list begin on a Monday, the exchange's file seven weeks later on a Tuesday. Its first week, its
// first two weeks and what it has of January are compared from that week's Monday on.
constexpr Stamp begins = on(2029, 12, 3), file_begins = on(2030, 1, 22), last = on(2030, 2, 8);
constexpr const char* timeframes[]{"W", "2W", "M"};

// The period that holds a date. Two weeks are counted from the first Monday of each year.
constexpr Stamp period_of(std::size_t timeframe, Stamp date) {
    if (timeframe == 2) return date < on(2030, 1, 1) ? 0 : date < on(2030, 2, 1) ? 1 : 2;
    const Stamp monday = date - (date + 3) % 7, of_2030 = on(2030, 1, 7);
    if (timeframe == 0) return monday;
    return monday >= of_2030 ? (monday - of_2030) / 14 : (monday - on(2029, 1, 1)) / 14 - 100;
}

struct Ask {
    std::size_t timeframe;
    bool ahead, made;  // with lookahead; by the script while it runs, else it is known before
};
std::vector<Ask> every_ask() {
    std::vector<Ask> asks;
    for (const bool made : {false, true})  // those known before come first
        for (std::size_t timeframe = 0; timeframe < std::size(timeframes); ++timeframe)
            for (const bool ahead : {false, true}) asks.push_back({timeframe, ahead, made});
    return asks;
}
const std::vector<Ask> asks = every_ask();

// What generated code builds for a request that the script makes while it runs.
struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    double shown = 0;

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event,
                    [&](const Bar& bar, bool complete) { if (complete || cursor.lookahead_on) shown = bar.close; },
                    [] {});
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    std::vector<double> shown = std::vector<double>(asks.size(), 0);
    std::vector<std::vector<double>> reads;  // by chart bar

    Script() { runtime_contexts().enable_history(); }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size() && !asks[i].made; ++i)
            register_security_eval(static_cast<int>(i), timeframes[asks[i].timeframe], input_tf_, asks[i].ahead, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        const auto at = static_cast<std::size_t>(id);
        if (complete || asks[at].ahead) shown[at] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            if (!asks[i].made) continue;
            const std::string timeframe = timeframes[asks[i].timeframe];
            const auto handle = service.get_or_create({100 + i, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(timeframe, asks[i].ahead, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).shown;
        }
        reads.push_back(shown);
    }
};

bool check(Stamp list_ends) {
    std::vector<Bar> rows, days;
    std::vector<Stamp> dates;  // of each row
    std::vector<std::pair<Stamp, Stamp>> list;
    for (Stamp date = begins; date <= last; ++date) {
        if (!trades(date)) continue;
        const Stamp opens = (date * 24 + 9) * hour, closes = opens + 6 * hour;
        if (date <= list_ends) list.emplace_back(opens, closes);
        const auto first = static_cast<double>(rows.size() + 1);
        for (Stamp at = opens; at < closes; at += hour) {
            const auto price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, at});
            dates.push_back(date);
        }
        const double close = rows.back().close + quarter;
        if (date >= file_begins) days.push_back({first, close, first, close, 6, opens});
    }
    Script script;
    script.set_syminfo_type("stock");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("0900-1500");
    const bool ready = script.set_symbol_calendar(list)
        && script.set_native_security_feed("D", days.data(), static_cast<int>(days.size()));
    script.run(rows.data(), static_cast<int>(rows.size()), "60", "60");
    const auto civil = native_calendar::native_civil_date(list_ends);
    const std::string name = "the list ends on " + std::to_string(civil.month) + '/' + std::to_string(civil.day);
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected " << rows.size() << " chart bars, got "
                  << script.reads.size() << ", error '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t i = 0; i < asks.size(); ++i) {
        const auto& ask = asks[i];
        double over = 0;  // the close of the last period that is over
        const auto period = [&](std::size_t row) { return period_of(ask.timeframe, dates[row]); };
        for (std::size_t row = 0, end = 0; row < rows.size(); ++row) {
            if (row == end)
                while (end < rows.size() && period(end) == period(row)) ++end;
            // Before the file begins the rows make the period, with their own prices.
            const double whole = rows[end - 1].close + (dates[end - 1] >= file_begins ? quarter : 0);
            if (row + 1 == end) over = whole;
            // The data can end inside the last one, and nothing says that it is over then.
            if (end == rows.size() && (ask.ahead || row + 1 == end)) break;
            const double want = ask.ahead ? whole : over, got = script.reads[row][i];
            if (got == want || dates[row] < file_begins - 1) continue;
            std::cerr << "FAIL [" << name << "] \"" << timeframes[ask.timeframe] << '"'
                      << (ask.ahead ? " with lookahead" : "") << (ask.made ? ", made while it runs" : "")
                      << ", on row " << row + 1 << " of " << rows.size() << ": expected " << want << ", got " << got
                      << '\n';
            ok = false;
            break;  // the first one says it
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    // On each date of the week that the file has, inside the next one, and with the data.
    for (const int day : {22, 23, 24, 25, 30}) ok &= check(on(2030, 1, day));
    ok &= check(last);
    return ok ? 0 : 1;
}
