#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <string>

namespace {
using namespace pineforge;

enum class Site { Registered, Runtime, OtherSymbol, LowerRegistered, LowerRuntime, LowerOtherSymbol };

struct Request final : source::PineStrategyHost {
    Request(const char* tf, Site where) : minutes(tf), site(where) {}
    std::string minutes;
    Site site;
    int completed = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        if (site == Site::Registered) register_security_eval(0, minutes, input_tf_, false, false);
        if (site == Site::OtherSymbol)
            register_security_eval(0, "TEST:B", minutes, input_tf_, false, false, false);
        if (site == Site::LowerRegistered) register_security_lower_tf_eval(0, minutes, input_tf_);
        if (site == Site::LowerOtherSymbol)
            register_security_lower_tf_eval(0, "TEST:B", minutes, input_tf_);
    }
    void on_source_bar(const Bar&) override {
        if (site == Site::Runtime) (void)make_runtime_security_cursor(minutes, false, false, false);
        if (site == Site::LowerRuntime) (void)make_runtime_security_cursor(minutes, false, false, true);
        ++completed;
    }
};

bool check(const char* minutes, Site site, const std::string& expected, const char* chart = "1D") {
    const Bar daily{10, 20, 5, 15, 100, 4LL * 24 * 60 * 60 * 1000};
    Request host(minutes, site);
    const bool lower = site == Site::LowerRegistered || site == Site::LowerRuntime
        || site == Site::LowerOtherSymbol;
    if (lower) {
        // Monday through Sunday: seven daily inputs make one weekly callback.
        Bar week[7];
        for (int i = 0; i < 7; ++i) {
            week[i] = daily;
            week[i].timestamp += i * 24LL * 60 * 60 * 1000;
        }
        host.run(week, 7, "1D", "1W");
    } else {
        host.run(&daily, 1, chart, chart);
    }
    const std::string api = lower ? "request.security_lower_tf" : "request.security";
    const auto failure = run_failure_value_of(host);
    const std::string args = failure.args ? *failure.args : "";
    const bool refused = !expected.empty();
    const auto code = refused ? RunFailureCode::pine_invalid_argument : RunFailureCode::none;
    const int bars = refused ? 0 : 1;
    if ((host.last_run_status() != 0) == refused && failure.code == code
        && host.last_error() == expected && host.completed == bars
        && (!refused || (args.find("\"argument\":\"RE10061\"") != std::string::npos
                      && args.find("\"function\":\"" + api + "\"") != std::string::npos)))
        return true;
    const char* label = site == Site::Runtime || site == Site::LowerRuntime ? "runtime" :
        site == Site::OtherSymbol || site == Site::LowerOtherSymbol ? "other symbol" : "registered";
    std::cerr << "FAIL " << label << " '" << minutes
              << "': expected " << bars << " completed bars, " << run_failure_code_name(code)
              << (refused ? " " + api + " RE10061, nonzero status" : ", status 0")
              << " '" << expected << "', got " << host.completed << ", "
              << run_failure_code_name(failure.code) << ", status " << host.last_run_status()
              << ' ' << args << " '" << host.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    // A minute count can cover one day at most.
    bool ok = check("1440", Site::Registered, "");  // 24 * 60
    ok &= check("2D", Site::Registered, "");         // two days, but no minute count
    ok &= check("1441", Site::Runtime,               // 24 * 60 + 1
        "Invalid value of the 'timeframe' argument ('1441') in the 'security' function.");
    const char* over = "Invalid value of the 'timeframe' argument ('1500') in the 'security' function.";
    ok &= check("1500", Site::Registered, over);     // 25 * 60
    ok &= check("1500", Site::OtherSymbol, over);    // 25 * 60, before feed lookup
    // 2880 = 2 * 1440 exceeds the minute limit before the weekly divisor
    // check (7 days / 2 days is not integral) or a foreign feed lookup.
    const char* two_days =
        "Invalid value of the 'timeframe' argument ('2880') in the 'security_lower_tf' function.";
    for (Site site : {Site::LowerRuntime, Site::LowerRegistered}) {
        ok &= check("2880", site, two_days);
        ok &= check("1440", site, "");  // 24 * 60 is allowed; seven fit in the week.
        ok &= check("1D", site, "");    // Day unit, not minutes; also seven per week.
    }
    ok &= check("2880", Site::LowerOtherSymbol, two_days);
    // Half a week = 7 * 1440 / 2: an exact divisor, still above the limit.
    ok &= check("5040", Site::LowerRuntime,
        "Invalid value of the 'timeframe' argument ('5040') in the 'security_lower_tf' function.");
    // Seconds cover one day at most, too: 86,400 are a day, 90,000 are 25 hours.
    ok &= check("86400S", Site::Registered, "");
    // A period is a whole number of minutes, or one of S, D, W and M with or without
    // a whole number before it. Any other text stops the run, and no bar completes.
    // Recorded on TradingView for "4H".
    for (const char* text : {"4H", "4h", "5x", "5 ", "-5", "1.5D", "0", "90000S"}) {
        const std::string value =
            std::string("Invalid value of the 'timeframe' argument ('") + text + "') in the '";
        for (Site site : {Site::Registered, Site::Runtime, Site::OtherSymbol})
            ok &= check(text, site, value + "security' function.");
        for (Site site : {Site::LowerRegistered, Site::LowerRuntime, Site::LowerOtherSymbol})
            ok &= check(text, site, value + "security_lower_tf' function.");
    }
    // On a chart of 30 seconds no period is finer than the bars. "" is the chart's own.
    for (const char* text : {"1", "240", "1440", "D", "1D", "30S", "W", "3M", ""})
        for (Site site : {Site::Registered, Site::Runtime}) ok &= check(text, site, "", "30S");
    return ok ? 0 : 1;
}
