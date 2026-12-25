// A request with gaps and lookahead for a timeframe shorter than the chart's, where no requested bar opens with the
// chart bar and the chart bar before has shown the last one before it already.
//
//   x = request.security(syminfo.tickerid, "15", close, barmerge.gaps_on, barmerge.lookahead_on)
//
// With gaps a chart bar that gets no new requested bar reads na, so each requested bar shows on one chart bar alone:
// in every way that the bars come in, for the chart's symbol and for another one, written in the script and made
// while it runs. Where the last requested bar before the opening has not been shown yet, the chart bar shows it.
// Each row of 15 minutes has its own number as its price. A reading is "first-last" of the rows that the requested
// bar holds. In the second hour and in the sixth only the first row comes, the third hour begins with its second
// row, and the seventh and the eighth with their third one. The prices are made up.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, midnight = 1'893'456'000'000;  // 1 January 2030, 00:00 UTC
const std::string other_symbol = "TEST:B";

enum class Way { rows, second_feed, own_bars, live };
constexpr const char* ways[]{"rows", "a feed beside the chart", "bars of its own timeframe", "a live run"};
struct Asked {
    const char* timeframe;
    int width;
    const char* shown;  // in the nine hours
};
// The eighth hour, 7:00, shows a bar of 6:45 or 6:30. No chart bar has shown that one before.
constexpr Asked asked[]{
    {"15", 15, "1 5 na 9 13 17 na 19 22"},
    {"30", 30, "1-2 5 6 9-10 13-14 17 na 18-19 22-23"},
    {"45", 45, "1-3 4-5 na 9-11 12-14 15-17 18 19 20-22"},
};

std::string held(const Bar& bar) {
    const auto number = [](double price) { return std::to_string(static_cast<int>(price)); };
    return bar.open == bar.close ? number(bar.close) : number(bar.open) + '-' + number(bar.close);
}

std::vector<Bar> quarters() {
    std::vector<Bar> rows;
    for (int place = 0; place < 36; ++place) {
        const int hour = place / 4, part = place % 4;
        if (((hour == 1 || hour == 5) && part > 0) || (hour == 2 && part < 1)
            || ((hour == 6 || hour == 7) && part < 2)) continue;
        const auto price = static_cast<double>(rows.size() + 1);
        rows.push_back({price, price, price, price, 1, midnight + place * 15 * minute});
    }
    return rows;
}

// The rows in bars of this many minutes, counted from midnight on.
std::vector<Bar> grouped(const std::vector<Bar>& rows, int width) {
    std::vector<Bar> bars;
    for (const Bar& row : rows) {
        const Stamp opens = row.timestamp - (row.timestamp - midnight) % (width * minute);
        if (bars.empty() || bars.back().timestamp != opens) {
            bars.push_back(row);
            bars.back().timestamp = opens;
        } else {
            bars.back().high = bars.back().close = row.close;
            ++bars.back().volume;
        }
    }
    return bars;
}
int count(const std::vector<Bar>& bars) { return static_cast<int>(bars.size()); }

struct Made final : RuntimeContextEvaluator {
    source::PineRuntimeSecurityCursor cursor;
    std::string value = "na";

    explicit Made(source::PineRuntimeSecurityCursor made) : cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) { value = held(bar); }, [&] { value = "na"; });
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Chart final : source::PineStrategyHost {
    const std::string timeframe;
    const bool other, made;
    std::string now = "na", shown;

    Chart(const std::string& requested, bool of_other, bool while_it_runs)
        : timeframe(requested), other(of_other), made(while_it_runs) {
        set_syminfo_type("crypto");
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_string("tickerid", "TEST:A");
        runtime_contexts().enable_history();
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (made) return;
        if (other) register_security_eval(0, other_symbol, timeframe, input_tf_, true, true, false);
        else register_security_eval(0, timeframe, input_tf_, true, true, false);
    }
    void evaluate_security(int, const Bar& bar, bool) override { now = held(bar); }
    void clear_security(int) override { now = "na"; }
    void on_source_bar(const Bar&) override {
        if (made) {
            auto& service = runtime_contexts();
            const auto handle = service.get_or_create({1, timeframe, service.active_context()}, [&] {
                return std::make_unique<Made>(other
                    ? make_runtime_security_cursor(other_symbol, timeframe, true, true, false)
                    : make_runtime_security_cursor(timeframe, true, true, false));
            });
            service.advance(handle, runtime_security_frontier());
            now = dynamic_cast<Made&>(service.published(handle)).value;
        }
        shown += (shown.empty() ? "" : " ") + now;
    }
};

bool check(Way way, const Asked& ask, bool other, bool made) {
    const auto rows = quarters(), hours = grouped(rows, 60), own = grouped(rows, ask.width);
    std::vector<Stamp> closes;
    for (const Bar& bar : own) closes.push_back(bar.timestamp + ask.width * minute);
    Chart chart(ask.timeframe, other, made);
    bool taken = !other || chart.set_symbol_feed(other_symbol, ask.timeframe, own.data(), closes.data(), count(own));
    if (way == Way::second_feed) taken = taken && chart.set_aux_security_feed(rows.data(), count(rows), "15");
    if (way == Way::own_bars) taken = taken && chart.set_native_security_feed(ask.timeframe, own.data(), count(own));
    if (taken && way == Way::live) {
        constexpr int known = 5;
        taken = chart.stream_begin(rows.data(), known, "15", "60");
        for (int row = known; taken && row < count(rows); ++row)
            taken = chart.stream_advance_time(rows[static_cast<std::size_t>(row)].timestamp)
                && chart.stream_push_bar(rows[static_cast<std::size_t>(row)]);
        taken = taken && chart.stream_end();
    } else if (taken && way == Way::rows) {
        chart.run(rows.data(), count(rows), "15", "60");
    } else if (taken) {
        chart.run(hours.data(), count(hours), "60", "60");
    }
    if (taken && chart.last_error().empty() && chart.shown == ask.shown) return true;
    std::cerr << "FAIL \"" << ask.timeframe << "\" of " << (other ? "another symbol" : "the chart's symbol")
              << (made ? ", made during the run, " : ", written in the script, ") << ways[static_cast<int>(way)]
              << ": expected '" << ask.shown << "', got '" << chart.shown << "' and '" << chart.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Way way : {Way::rows, Way::second_feed, Way::own_bars, Way::live})
        for (const Asked& ask : asked)
            for (const bool other : {false, true})
                for (const bool made : {false, true})
                    // A live run takes no bars of another symbol.
                    if (!(other && way == Way::live)) ok &= check(way, ask, other, made);
    return ok ? 0 : 1;
}
