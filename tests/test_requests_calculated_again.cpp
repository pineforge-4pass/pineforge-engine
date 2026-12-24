// SPDX-License-Identifier: Apache-2.0
// A run remembers one number for its inputs, one for each place of a request, and those of the last
// two chart bars. Every run here comes back to numbers that it has given: it calculates a bar again
// at a fill, at every tick of the history, inside the bar magnifier or at every live trade. The
// script has a request in a loop, one inside another request and one that it asks for only on some
// bars. It has to read the values worked out by hand from the prices, as on a run that calculates
// each bar once.
#include <pineforge/checked_settings.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000, midnight = 1'704'067'200'000; // in UTC
// Rows of five minutes on a chart of 30 minutes. A live run knows the first three chart bars.
constexpr int in_bar = 6, chart_bars = 24, rows = chart_bars * in_bar, known = 3 * in_bar;
constexpr double none = std::numeric_limits<double>::quiet_NaN();

enum class Way { Once, EveryFill, EveryHistoryTick, Magnifier, LiveBars, EveryTrade };
constexpr const char* ways[] = {"one calculation for each bar", "a calculation at every fill",
                                "a calculation at every tick of the history", "the bar magnifier",
                                "a live run on finished bars", "a live run with a calculation at every trade"};

using Values = std::array<double, 6>;
constexpr const char* reads_of[] = {"an hour in the loop", "two hours in the loop", "the first five minutes",
                                    "an hour after a pause", "the first five minutes after a pause",
                                    "an hour inside two hours"};
// Five requests on the chart have two places each, and so has the one inside another. That one has
// a place, and so has the input.
constexpr std::size_t places = 5 * 2 + 2 + 1 + 1;

// What a generated script keeps for a request that is made while the script runs.
struct Request final : RuntimeContextEvaluator {
    const source::PineStrategyHost& host;
    source::PineRuntimeSecurityCursor cursor;
    // With lookahead a longer bar shows the first of the finer ones, which is a value of its own.
    Bar newest{none, none, none, none, 0, 0}, first = newest;

    Request(const source::PineStrategyHost& asks, source::PineRuntimeSecurityCursor made)
        : host(asks), cursor(std::move(made)) {}
    void consume(RuntimeContextService&, RuntimeContextHandle, const RuntimeContextEvent& event) override {
        cursor.feed(event, [&](const Bar& bar, bool) {
            newest = bar;
            if (host.current_request_delivery(cursor).eligible) first = bar;
        }, [] {});
    }
    const Bar& shown() const {
        return host.current_request_read(cursor).action == source::PineRequestReadAction::Selected ? first : newest;
    }
    std::uint64_t storage_bytes() const noexcept override { return sizeof(*this); }
};

struct Host final : source::PineStrategyHost {
    const Way way;
    std::map<std::int64_t, Values> reads; // by chart bar, of its last calculation
    std::size_t numbers = 0, bars = 0;    // the most that the run remembered at one time
    int calculations = 0;
    double inside = none, aside = none;

    explicit Host(Way played) : way(played) {
        source::PineStrategyConfig config{};
        config.calc_on_order_fills = way == Way::EveryFill || way == Way::Magnifier;
        if (way == Way::EveryHistoryTick) {
            config.calc_on_every_history_tick = true;
            config.varip_storage = source::PineVaripStorage::OutsideStore;
        }
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        runtime_contexts().enable_history();
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "120", input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar&, bool) override {
        const double low = ask(5, "60", false).low;
        if (current_request_delivery(id).actual_complete) inside = low;
    }
    void snapshot_script_state() override { aside = inside; }
    void restore_script_state() override { inside = aside; }
    void commit_script_state() override { aside = inside; }

    const Bar& ask(std::uint64_t site, const std::string& timeframe, bool lookahead) {
        auto& service = runtime_contexts();
        const auto handle = service.get_or_create({site, timeframe, service.active_context()}, [&] {
            return std::make_unique<Request>(*this, make_runtime_security_cursor(timeframe, lookahead, false, false));
        });
        service.advance(handle, runtime_security_frontier());
        return dynamic_cast<const Request&>(service.published(handle)).shown();
    }

    void on_source_bar(const Bar& bar) override {
        ++calculations;
        Values& read = reads[bar.timestamp];
        std::size_t at = 0;
        for (const char* timeframe : {"60", "120"}) read[at++] = ask(1, timeframe, false).close;
        read[at++] = ask(2, "5", true).close;
        // Four bars go by before these two are asked for again.
        const bool asks = pine_bar_index() % 5 == 4;
        read[at++] = asks ? ask(3, "60", false).close : none;
        read[at++] = asks ? ask(4, "5", true).close : none;
        read[at] = inside;
        if (pine_bar_index() % 2) strategy_close("A");
        else strategy_entry("A", true);
        numbers = std::max(numbers, request_caller_ids_.rows().size());
        bars = std::max(bars, request_chart_callers_.size());
    }
};
} // namespace

extern "C" std::uint32_t strategy_capabilities_api_version() { return PF_CAPABILITIES_API_VERSION; }

extern "C" int strategy_capabilities_receipt(pf_strategy_t handle, char* json, std::size_t capacity,
                                             std::size_t* required, char* error, std::size_t size) {
    return pineforge::checked_settings::boundary(error, size, [&] {
        const auto* host = dynamic_cast<Host*>(static_cast<pineforge::BacktestEngine*>(handle));
        const std::string every = host && host->way == Way::EveryTrade ? "true" : "false";
        pineforge::checked_settings::receipt(
            "{\"version\":1,\"declarations\":{\"calc_on_every_tick\":" + every +
            ",\"currency\":\"currency.NONE\"},\"unresolved\":[]}", json, capacity, required);
    });
}

namespace {
bool live(Way way) { return way == Way::LiveBars || way == Way::EveryTrade; }

// The k-th row trades at the price k. With lookahead a chart bar reads the five minutes at its
// opening, over history and live (docs/pages/mtf.md).
// expectation corrected: the newest row on a live bar -> its first one, because such a request held the
// later rows back only where it was written in the script. Now it does so where it is made during the run.
Values expected(int bar) {
    const auto close_of = [&](int width) { return bar < width ? none : 1.0 * in_bar * width * (bar / width); };
    const double hour = close_of(2), two_hours = close_of(4), first = (bar - 1) * in_bar + 1;
    const bool asks = bar % 5 == 0;
    // The second of the two hours has twelve rows.
    return {hour, two_hours, first, asks ? hour : none, asks ? first : none, two_hours - 11};
}

bool play(Host& host, const std::vector<Bar>& feed) {
    if (!live(host.way)) {
        host.run(feed.data(), rows, "5", "30", host.way == Way::Magnifier);
        return true;
    }
    const bool trades = host.way == Way::EveryTrade;
    bool ok = host.stream_begin(feed.data(), known, "5", "30");
    // A mark before the first trade says that this feed sends marks.
    if (trades) ok = ok && host.stream_push_calculation(feed[known - 1].close, feed[known].timestamp);
    std::uint64_t number = 0;
    for (int row = known; ok && row < rows; ++row) {
        const Bar& bar = feed[static_cast<std::size_t>(row)];
        if (!trades) {
            ok = host.stream_push_bar(bar);
            continue;
        }
        // The second trade takes the first one back.
        auto time = bar.timestamp;
        for (const double price : {bar.close + 100, bar.close}) {
            time += 1000;
            ok = ok && host.stream_push_tick({time, ++number, price, 1}) && host.stream_push_calculation(price, time);
        }
        ok = ok && host.stream_advance_time(bar.timestamp + 5 * minute);
    }
    return ok && host.stream_end();
}

bool check(Way way) {
    std::vector<Bar> feed;
    for (int row = 1; row <= rows; ++row) {
        const double price = row;
        feed.push_back({price, price, price, price, 1, midnight + (row - 1) * 5 * minute});
    }
    Host host(way);
    const char* const name = ways[static_cast<int>(way)];
    const bool played = play(host, feed), again = way != Way::Once && way != Way::LiveBars;
    if (!played || !host.last_error().empty() || host.reads.size() != chart_bars
        || (host.calculations > chart_bars) != again) {
        std::cerr << "NOT COMPARED " << name << ": error '" << host.last_error() << "', " << host.reads.size()
                  << " chart bars of " << chart_bars << ", " << host.calculations << " calculations\n";
        return false;
    }
    bool ok = true;
    int bar = 0;
    for (const auto& read : host.reads) {
        const Values wanted = expected(++bar);
        for (std::size_t i = 0; i < wanted.size(); ++i) {
            const double got = read.second[i];
            if (got == wanted[i] || (std::isnan(got) && std::isnan(wanted[i]))) continue;
            std::cerr << "FAIL " << name << ", chart bar " << bar << ", " << reads_of[i] << ": expected "
                      << wanted[i] << ", got " << got << '\n';
            ok = false;
        }
    }
    if (host.numbers > places || host.bars > 2) {
        std::cerr << "FAIL " << name << ": the run remembers " << host.numbers << " numbers of at most " << places
                  << " and " << host.bars << " chart bars of at most 2\n";
        ok = false;
    }
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (const Way way : {Way::Once, Way::EveryFill, Way::EveryHistoryTick, Way::Magnifier, Way::LiveBars,
                          Way::EveryTrade}) ok &= check(way);
    return ok ? 0 : 1;
}
