// A text that names no period stops the run where time(), time_close(), timeframe.change()
// or timeframe.in_seconds() asks for it, on the first bar already. A period is a whole
// number of minutes, or one of S, D, W and M with or without a whole number before it; an
// empty text is the chart's own. The text is the value of an input that the host passes in.
// Recorded on TradingView for time("4H") and timeframe.change("4H"). Prices are made up.
#include <pineforge/run_failure.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include <iostream>
#include <string>

namespace {
using namespace pineforge;

enum class Call { time, time_close, earlier_time, change, in_seconds };
constexpr Call calls[] = {
    Call::time, Call::time_close, Call::earlier_time, Call::change, Call::in_seconds};

const char* name_of(Call call) {
    switch (call) {
    case Call::time: return "time";
    case Call::time_close: return "time_close";
    case Call::earlier_time: return "time with bars_back";
    case Call::change: return "timeframe.change";
    case Call::in_seconds: return "timeframe.in_seconds";
    }
    return "";
}

struct Reader final : source::PineStrategyHost {
    explicit Reader(Call asked) : call(asked) {}
    Call call;
    int completed = 0;

    void on_source_bar(const Bar& bar) override {
        // The default is a period, so an input that doesn't arrive shows.
        const std::string text = get_input_string("Period", "60");
        const auto& tz = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        const auto at = bar.timestamp;
        switch (call) {
        case Call::time:
            (void)pine_time(at, text, "", "", session_timeframe(), tz, hours);
            break;
        case Call::time_close:
            (void)pine_time_close(at, text, "", "", session_timeframe(), tz, hours);
            break;
        case Call::earlier_time:
            (void)pine_time_offset(at, 1, text, "", "", 0, false);
            break;
        case Call::change:
            (void)tf_change(prev_bar_timestamp_, at, text, tz, hours);
            break;
        case Call::in_seconds:
            (void)tf_to_seconds(text);
            break;
        }
        ++completed;
    }
};

bool check(Call call, const std::string& text, bool refused) {
    // Monday, 3 February 2025, 00:00 and 00:01 UTC.
    const Bar bars[] = {{50, 52, 49, 51, 1, 1'738'540'800'000}, {51, 53, 50, 52, 1, 1'738'540'860'000}};
    Reader reader(call);
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session("24x7");
    reader.set_input("Period", text);
    reader.run(bars, 2, "1", "1");
    const auto failure = run_failure_value_of(reader);
    const std::string args = failure.args ? *failure.args : "";
    const std::string words = refused ? "Cannot parse resolution '" + text + "'. - Invalid format" : "";
    const auto code = refused ? RunFailureCode::pine_invalid_argument : RunFailureCode::none;
    const int completed = refused ? 0 : 2;
    if ((reader.last_run_status() != 0) == refused && reader.completed == completed
        && reader.last_error() == words && failure.code == code
        && (!refused || args == R"({"argument":"timeframe","rule":"unparseable"})"))
        return true;
    std::cerr << "FAIL " << name_of(call) << " '" << text << "': expected " << completed
              << " completed bars, " << run_failure_code_name(code) << " '" << words << "', got "
              << reader.completed << ", " << run_failure_code_name(failure.code) << ", status "
              << reader.last_run_status() << ' ' << args << " '" << reader.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const Call call : calls) {
        for (const char* text : {"4H", "4h", "5x", "5 ", "-5", "1.5D", "0"}) ok &= check(call, text, true);
        // "05" is a whole number of minutes too.
        for (const char* text : {"1", "240", "1440", "D", "1D", "30S", "W", "3M", "", "05"})
            ok &= check(call, text, false);
    }
    return ok ? 0 : 1;
}
