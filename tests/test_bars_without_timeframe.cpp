// A run that is given no timeframe takes the distance between its bars for it. Where that is
// no timeframe, the run stops before the script's first bar and asks for input_tf by name.
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t minute = 60'000;

// Of another symbol's hourly bars. The script makes the last one only during the run.
enum class Request { none, registered, chosen };

struct Reader final : source::PineStrategyHost {
    const Request request;
    int calls = 0;
    std::int64_t length = 0;  // Of the last bar, from its opening to its close.

    explicit Reader(Request asked = Request::none) : request(asked) {
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (request == Request::registered) register_security_eval(0, "TEST:OTHER", "60", input_tf_, false);
    }
    void on_source_bar(const Bar& bar) override {
        ++calls;
        if (request == Request::none) length = time_close() - bar.timestamp;
        if (request == Request::chosen)
            (void)make_runtime_security_cursor("TEST:OTHER", std::string("60"), false, false, false);
    }
};

bool failed = false;

void check(bool holds, const std::string& what) {
    if (holds) return;
    std::cerr << "FAIL " << what << '\n';
    failed = true;
}

std::vector<Bar> bars_apart(std::int64_t distance) {
    std::vector<Bar> bars;
    for (int i = 0; i < 8; ++i)
        bars.push_back({100, 101, 99, 100, 1, 1'704'067'200'000 + i * distance});  // From 1 January 2024 on.
    return bars;
}

void takes_the_distance(std::int64_t distance, const std::string& timeframe) {
    const auto bars = bars_apart(distance);
    Reader host;
    host.run(bars.data(), static_cast<int>(bars.size()));
    const auto state = host.native_state();
    const std::string taken = state.spec ? state.spec->input_tf : std::string{};
    check(host.last_error().empty() && taken == timeframe && host.length == distance,
          "bars " + std::to_string(distance / 1000) + " seconds apart: expected \"" + timeframe + "\", got \""
              + taken + "\" with bars of " + std::to_string(host.length / 1000) + " seconds; "
              + host.last_error());
}

void asked(const std::string& run, Reader& host, int calls = 0,
           const std::string& words = "cannot infer input timeframe from the distance between the bars") {
    const std::string code = strategy_get_last_error_code(
        static_cast<pf_strategy_t>(static_cast<BacktestEngine*>(&host)));
    check(host.last_error() == words + "; pass input_tf explicitly"
              && code == "run_options_rejected" && host.calls == calls,
          run + ": expected the run to ask for input_tf, got " + std::to_string(host.calls)
              + " bars and '" + host.last_error() + "'");
}

// Runs a single bar without a timeframe beside another symbol's hours.
void asks_for_a_request(Request request, int calls, const std::string& words) {
    const auto hours = bars_apart(60 * minute);
    std::vector<std::int64_t> ends;
    for (const auto& bar : hours) ends.push_back(bar.timestamp + 60 * minute);
    const int count = static_cast<int>(hours.size());
    Reader host(request);
    check(host.set_symbol_feed("TEST:OTHER", "60", hours.data(), ends.data(), count), "the other symbol's bars");
    host.run(hours.data(), 1, "", "");
    asked(calls ? "a request of another symbol, made during the run" : "a request of another symbol", host,
          calls, words);
}

} // namespace

int main() {
    takes_the_distance(45 * minute, "45");
    takes_the_distance(10 * minute, "10");
    takes_the_distance(minute / 2, "30S");

    const auto bars = bars_apart(90'000);
    const int count = static_cast<int>(bars.size());
    {
        Reader host;
        host.run(bars.data(), count);
        asked("bars 90 seconds apart", host);
    }
    // A single bar has no distance. Its run asks as soon as it needs a timeframe.
    {
        Reader host;
        host.run(bars.data(), 1, "", "", true);
        asked("a single bar with the bar magnifier", host);
    }
    {
        Reader host;
        host.run(bars.data(), 1, "", "15");
        asked("a single bar on a chart of 15 minutes", host);
    }
    {
        Reader host;
        check(!host.stream_begin(bars.data(), 1, "", ""), "a live run begins with a single bar");
        asked("a live run with a single bar", host);
    }
    // A request needs one, too: it shows what has been read by the chart bar's end. Of the
    // chart's own symbol the tests of requests say so.
    asks_for_a_request(Request::registered, 0,
                       "request.security cannot infer input timeframe from available input bars");
    asks_for_a_request(Request::chosen, 1, "request.security cannot infer input timeframe");
    // The short form of a run goes on with its one bar and without the script's requests.
    {
        Reader host(Request::registered);
        host.run(bars.data(), 1);
        check(host.last_error().empty() && host.calls == 1,
              "the short form with a single bar: " + std::to_string(host.calls) + " bars; " + host.last_error());
    }

    // The caller's word stands, whatever the distance is.
    {
        Reader host;
        host.run(bars.data(), count, "1", "1");
        check(host.last_error().empty() && host.calls == count,
              "bars called minutes: " + std::to_string(host.calls) + " bars; " + host.last_error());
    }
    if (!failed) std::cout << "test_bars_without_timeframe: ok\n";
    return failed ? 1 : 0;
}
