#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// On a chart within the day that has early and late bars, a requested day or week "holds these hours alone, as on
// TradingView. With `0930-1600` it opens at 09:30 and has the prices and the volume of the bars up to 16:00, and it
// still ends with the last late bar" (docs/pages/mtf.md). So it does where the first date of the data opens later than
// the usual early trading, by the list of all trading days or by its first bar, and where the exchange's own bars of
// days are handed in. There the first week was over with the first late bar of its Monday, and it had the prices of
// its Friday already.
//
// The k-th row trades at k, and the exchange's own days close a quarter above theirs. So a requested bar shows the
// number of its last regular row. The dates and the hours are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr int length = 15;                                     // of a row, in minutes
constexpr int early = 360, opens = 540, closes = 900, late = 1080;  // in minutes of the date
constexpr int all_dates = 16;                                  // date 0 is Monday, 10 March 2031
constexpr double quarter = 0.25;

constexpr Stamp instant(int date, int at) {
    return ((native_calendar::native_civil_days(2031, 3, 10) + date) * 1440 + at) * minute;
}
// The first date and the second Monday begin to trade later than the others.
constexpr int begins(int date) { return date == 0 ? 525 : date == 7 ? 450 : early; }

struct Row {
    int date, at;  // in minutes of the date
};
std::vector<Row> rows_of() {
    std::vector<Row> rows;
    for (int date = 0; date < all_dates; ++date)
        for (int at = begins(date); date % 7 < 5 && at < late; at += length) rows.push_back({date, at});
    return rows;
}

struct Ask {
    const char* timeframe;
    bool made;  // by the script while it runs, else it is known before
};
const std::vector<Ask> asks{{"D", false}, {"W", false}, {"D", true}, {"W", true}};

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

// Keeps the close that each request shows on each chart bar, 0 where it shows nothing.
struct Script final : source::PineStrategyHost {
    std::vector<double> shown = std::vector<double>(asks.size(), 0);
    std::vector<std::pair<double, std::vector<double>>> reads;  // with the chart bar's close

    Script() { runtime_contexts().enable_history(); }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < asks.size(); ++i)
            if (!asks[i].made) register_security_eval(static_cast<int>(i), asks[i].timeframe, input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) shown[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar& bar) override {
        auto& service = runtime_contexts();
        for (std::size_t i = 0; i < asks.size(); ++i) {
            const Ask& ask = asks[i];
            if (!ask.made) continue;
            const auto handle = service.get_or_create({100 + i, ask.timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(make_runtime_security_cursor(ask.timeframe, false, false, false));
            });
            service.advance(handle, runtime_security_frontier());
            shown[i] = dynamic_cast<Made&>(service.published(handle)).value;
        }
        reads.emplace_back(bar.close, shown);
    }
};

// `listed`: the run has a list of all trading days, `filed`: the exchange's own bars of days.
bool check(int width, bool listed, bool filed) {
    const auto rows = rows_of();
    std::vector<Bar> input, days;
    std::vector<std::pair<Stamp, Stamp>> list;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto [date, at] = rows[i];
        const auto price = static_cast<double>(i + 1);
        input.push_back({price, price, price, price, 1, instant(date, at)});
        if (i == 0 || date != rows[i - 1].date) list.emplace_back(instant(date, at), instant(date, late));
        if (at < opens || at >= closes) continue;
        if (at == opens) days.push_back(input.back());
        days.back().high = days.back().close = price + quarter;
        days.back().volume += at == opens ? 0 : 1;
    }
    Script script;
    script.set_syminfo_type("stock");
    script.set_syminfo_timezone("UTC");
    script.set_syminfo_session("0600-1800:23456");
    bool ready = script.set_syminfo_string("session_kind", "extended")
        && script.set_syminfo_string("extended_hours", "0600-1800")
        && script.set_syminfo_string("regular_hours", "0900-1500:23456");
    if (listed) ready = script.set_symbol_calendar(list) && ready;
    if (filed) ready = script.set_native_security_feed("D", days.data(), static_cast<int>(days.size())) && ready;
    script.run(input.data(), static_cast<int>(input.size()), std::to_string(length), std::to_string(width));
    const std::string name = "chart " + std::to_string(width) + (listed ? ", with a list of all trading days" : "")
        + (filed ? ", with the exchange's own days" : "");
    if (!ready || script.last_run_status() || !script.last_error().empty() || script.reads.empty()) {
        std::cerr << "NOT COMPARED [" << name << "]: expected a run, got " << script.reads.size()
                  << " chart bars, error '" << script.last_error() << "'\n";
        return false;
    }

    bool ok = true;
    for (std::size_t request = 0; request < asks.size(); ++request) {
        const bool week = std::string(asks[request].timeframe) == "W";
        const auto of = [&](std::size_t row) { return week ? rows[row].date / 7 : rows[row].date; };
        double regular = 0, expected = 0;  // the last regular row so far, and that of the last bar that is over
        std::size_t next = 0;
        for (const auto& [close, shown] : script.reads) {
            for (; next < static_cast<std::size_t>(close); ++next) {
                if (rows[next].at >= opens && rows[next].at < closes) regular = static_cast<double>(next + 1);
                // The data end on a Tuesday, with its last late bar: that day is over, its week isn't.
                const bool over = next + 1 < rows.size() ? of(next + 1) != of(next) : !week;
                if (over) expected = regular + (filed ? quarter : 0);
            }
            if (shown[request] == expected) continue;
            const Row& row = rows[next - 1];
            std::cerr << "FAIL [" << name << "] " << asks[request].timeframe
                      << (asks[request].made ? ", made while it runs" : "") << ", on the chart bar that ends with row "
                      << close << ", of day " << row.date << ": expected " << expected << ", got " << shown[request]
                      << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const int width : {15, 60, 120})
        for (const bool listed : {false, true})
            for (const bool filed : {false, true}) ok &= check(width, listed, filed);
    return ok ? 0 : 1;
}
