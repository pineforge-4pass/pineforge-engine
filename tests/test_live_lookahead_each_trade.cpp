#include <pineforge/checked_settings.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// A live script with calc_on_every_tick = true calculates at each trade. With lookahead on it reads the
// requested bar there up to the newest trade (docs/pages/mtf.md): a finer bar the one at the chart bar's
// opening, a longer one the period so far. That holds for a request that the script makes while it runs
// as well as for one that is written in it, and for one in the expression of another. A made one had only
// the rows that were over. On the first trades of a chart bar it showed the chart bar before.
//
// Rows of one minute on a chart of 15 minutes. Minute k trades at k + 0.5 and then at k + 1. The run knows
// the first chart bar when it begins. The prices are made up.

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000, midnight = 1'893'456'000'000;  // in UTC
constexpr double none = std::numeric_limits<double>::quiet_NaN();
constexpr int chart = 15, known = chart, last = 75;  // in minutes

struct Ask {
    const char* timeframe;
    int width;            // in minutes
    bool gaps = false;
    bool inside = false;  // in the expression of a request of an hour
};
constexpr Ask requests[]{{"1", 1}, {"5", 5}, {"15", 15}, {"60", 60}, {"60", 60, true}, {"5", 5, false, true}};
constexpr std::size_t count = std::size(requests);
constexpr const char* hour = "60";

// What a request shows after a trade at `price` in this minute. The prices only rise, so a requested bar
// that is over keeps its last minute's close, and one that still runs has the newest price.
double expected(const Ask& ask, int at, double price) {
    const int opens = at - at % (ask.inside ? 60 : std::max(chart, ask.width));
    // With gaps on only the chart bar that opens a requested bar shows it.
    if (ask.gaps && at / chart != opens / chart) return none;
    return std::min(price, 1.0 * (opens + ask.width));
}

struct Script;

// What a generated script keeps for a request that is made while the script runs. `inner` is the place of
// the request that stands in its expression, or -1.
struct Made final : RuntimeContextEvaluator {
    Script& script;
    source::PineRuntimeSecurityCursor cursor;
    const int inner;
    double value = none, first = none;

    Made(Script& runs, source::PineRuntimeSecurityCursor made, int inside)
        : script(runs), cursor(std::move(made)), inner(inside) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override;
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Script final : source::PineStrategyHost {
    int at = 0;  // the minute that trades
    bool live = false, ok = true;
    int calculations = 0;

    Script() {
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_mintick(0.5);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        runtime_contexts().enable_history();
    }
    // Which of its two values a generated script reads.
    template <class Asked>
    static bool takes_first(const source::PineStrategyHost& host, const Asked& asked) {
        return host.current_request_read(asked).action == source::PineRequestReadAction::Selected;
    }
    double made(std::uint64_t site, const std::string& timeframe, bool gaps, int inner = -1) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({site, timeframe, service.active_context()}, [&] {
            return std::make_unique<Made>(*this, make_runtime_security_cursor(timeframe, true, gaps, false), inner);
        });
        service.advance(handle, runtime_security_frontier());
        const auto& read = dynamic_cast<const Made&>(service.published(handle));
        return takes_first(*this, read.cursor) ? read.first : read.value;
    }

private:
    double value_[count], first_[count];

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < count; ++i) {
            const Ask& ask = requests[i];
            value_[i] = first_[i] = none;
            register_security_eval(static_cast<int>(i), ask.inside ? hour : ask.timeframe, input_tf_, true, ask.gaps);
        }
    }
    void evaluate_security(int request, const Bar& bar, bool) override {
        const auto i = static_cast<std::size_t>(request);
        value_[i] = requests[i].inside ? made(100 + i, requests[i].timeframe, false) : bar.close;
        if (current_request_delivery(request).eligible) first_[i] = value_[i];
    }
    void clear_security(int request) override { value_[static_cast<std::size_t>(request)] = none; }
    void on_source_bar(const Bar& bar) override {
        for (std::size_t i = 0; i < count; ++i) {
            const Ask& ask = requests[i];
            const double read[]{takes_first(*this, static_cast<int>(i)) ? first_[i] : value_[i],
                                ask.inside ? made(1 + i, hour, false, static_cast<int>(i))
                                           : made(1 + i, ask.timeframe, ask.gaps)};
            if (!live) continue;
            const double want = expected(ask, at, bar.close);
            for (const bool during : {false, true}) {
                const double got = read[during];
                if (got == want || (std::isnan(got) && std::isnan(want))) continue;
                ok = false;
                std::cerr << "FAIL " << ask.timeframe << (ask.gaps ? ", gaps" : "")
                          << (ask.inside ? " inside an hour" : "") << (during ? ", made during the run" : "")
                          << ", minute " << at << (is_last_tick() ? ", at the close" : "") << " at " << bar.close
                          << ": expected " << want << ", got " << got << '\n';
            }
        }
        if (live) ++calculations;
    }
};

void Made::consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) {
    cursor.feed(event, [&](const Bar& bar, bool) {
        const source::PineRuntimeSecurityScope body(script, cursor);
        value = inner < 0 ? bar.close
                          : script.made(200, requests[static_cast<std::size_t>(inner)].timeframe, false);
        if (script.current_request_delivery(cursor).eligible) first = value;
    }, [&] { if (cursor.gaps_on) value = none; });
}
}  // namespace

extern "C" std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

extern "C" int strategy_capabilities_receipt(pf_strategy_t, char* json, std::size_t capacity,
                                             std::size_t* required, char* error, std::size_t size) {
    return pineforge::checked_settings::boundary(error, size, [&] {
        pineforge::checked_settings::receipt(
            "{\"version\":1,\"declarations\":{\"calc_on_every_tick\":true,\"currency\":\"currency.NONE\"},"
            "\"unresolved\":[]}", json, capacity, required);
    });
}

int main() {
    const auto opening = [](int row) { return midnight + row * minute; };
    std::vector<Bar> bars;
    for (int row = 0; row < known; ++row) {
        const double price = row + 1;
        bars.push_back({price, price, price, price, 1, opening(row)});
    }
    Script script;
    // A mark before the first trade says that this feed sends marks.
    bool taken = script.stream_begin(bars.data(), known, "1", "15")
        && script.stream_push_calculation(known, opening(known));
    script.live = true;
    std::uint64_t number = 0;
    for (int row = known; taken && row < last; ++row) {
        script.at = row;
        auto time = opening(row);
        for (const double price : {row + 0.5, row + 1.0}) {
            time += 1000;
            taken = taken && script.stream_push_tick({time, ++number, price, 1})
                && script.stream_push_calculation(price, time);
        }
        taken = taken && script.stream_advance_time(opening(row + 1));
    }
    taken = taken && script.stream_end(false);
    // Two for each minute and one for each chart bar's end.
    constexpr int wanted = 2 * (last - known) + (last - known) / chart;
    if (!taken || !script.last_error().empty() || script.calculations != wanted) {
        std::cerr << "NOT COMPARED: expected " << wanted << " calculations without an error, got "
                  << script.calculations << " and '" << script.last_error() << "'\n";
        return 1;
    }
    return script.ok ? 0 : 1;
}
