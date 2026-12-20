#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <optional>
#include <vector>

namespace {
using pineforge::Bar;
using Code = pineforge::RunFailureCode;
using Arrays = std::vector<std::vector<double>>;
constexpr char valid[] = "TEST:LISTED", invalid[] = "TEST:GONE";
constexpr std::int64_t start = 86'400'000, minute = 60'000;

Bar bar(int offset, double price) {
    return {price, price, price, price, 1, start + offset * minute};
}

const Bar chart[] = {bar(0, 50), bar(5, 51), bar(10, 52)};
const Bar feed[] = {bar(1, 11), bar(4, 14), bar(10, 20)};
const std::int64_t ends[] = {start + 2 * minute, start + 5 * minute, start + 11 * minute};
const Arrays prices{{11, 14}, {}, {20}}, empty(3);

struct Host final : pineforge::source::PineStrategyHost {
    const char* symbol = valid;
    std::optional<bool> ignore;
    std::vector<double> current;
    Arrays seen;

    void configure_security_evaluators() override {
        if (ignore.has_value())
            register_security_lower_tf_eval(0, symbol, "1", input_tf_, *ignore);
        else
            register_security_lower_tf_eval(0, symbol, "1", input_tf_);
    }
    void evaluate_security(int id, const Bar& child, bool publish) override {
        if (!publish) return;
        if (security_lower_tf_sub_bar_index(id) == 0) current.clear();
        current.push_back(child.close);
    }
    void clear_security(int) override { current.clear(); }
    void on_source_bar(const Bar&) override {
        seen.push_back(current);
        // An edit to one bar's array must not appear on the next bar or run.
        current.push_back(-1);
    }
};

bool check(Host& host, const char* row, bool live, Code expected, const Arrays& want = {}) {
    host.seen.clear();
    bool completed;
    if (live) {
        completed = host.stream_begin(chart, 1, "5", "5")
            && host.stream_push_bar(chart[1]) && host.stream_push_bar(chart[2])
            && host.stream_end();
    } else {
        host.run(chart, 3, "5", "5");
        completed = host.last_error().empty() && host.last_run_status() == 0;
    }
    const auto code = pineforge::run_failure_value_of(host).code;
    const bool success = expected == Code::none;
    if (completed != success || code != expected || host.last_error().empty() != success
        || (success && host.last_run_status() != 0)) {
        std::cerr << "FAIL " << row << ": expected " << pineforge::run_failure_code_name(expected)
                  << ", got " << pineforge::run_failure_code_name(code)
                  << ", status " << host.last_run_status() << ", '" << host.last_error() << "'\n";
        return false;
    }
    if (host.seen.size() != want.size()) {
        std::cerr << "NOT COMPARED " << row << ": expected " << want.size()
                  << " chart bars, got " << host.seen.size() << '\n';
        return false;
    }
    for (std::size_t i = 0; i < want.size(); ++i) {
        if (host.seen[i] == want[i]) continue;
        std::cerr << "FAIL " << row << " bar " << i << ": expected [";
        for (double x : want[i]) std::cerr << ' ' << x;
        std::cerr << " ], got [";
        for (double x : host.seen[i]) std::cerr << ' ' << x;
        std::cerr << " ]\n";
        return false;
    }
    return true;
}

bool prepare(Host& host, bool install_feed) {
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    if (host.set_syminfo_string("tickerid", "TEST:CHART")
        && host.set_symbol_facts(valid, "valid", "true")
        && host.set_symbol_facts(invalid, "valid", "false")
        && (!install_feed || host.set_symbol_feed(valid, "1", feed, ends, 3))) return true;
    std::cerr << "NOT COMPARED: expected symbol setup with " << (install_feed ? 3 : 0)
              << " feed bars, got '" << host.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    Host history;
    if (!prepare(history, true)) return 1;
    bool ok = check(history, "valid default", false, Code::none, prices);
    history.ignore = true;
    history.symbol = invalid;
    ok &= check(history, "invalid on after valid", false, Code::none, empty);
    history.symbol = valid;
    ok &= check(history, "valid on after invalid", false, Code::none, prices);
    history.ignore = false;
    ok &= check(history, "valid off", false, Code::none, prices);
    history.symbol = invalid;
    ok &= check(history, "invalid off", false, Code::request_symbol_invalid);
    Host legacy;
    if (!prepare(legacy, false)) return 1;
    legacy.symbol = invalid;
    ok &= check(legacy, "invalid default", false, Code::request_symbol_invalid);

    Host stream;
    if (!prepare(stream, false)) return 1;
    stream.symbol = invalid;
    stream.ignore = true;
    ok &= check(stream, "live invalid on", true, Code::none, empty);
    ok &= check(stream, "live invalid on again", true, Code::none, empty);
    stream.ignore = false;
    ok &= check(stream, "live invalid off", true, Code::request_symbol_invalid);

    for (bool ignore : {false, true}) {
        Host missing, installed;
        if (!prepare(missing, false) || !prepare(installed, true)) return 1;
        missing.ignore = installed.ignore = ignore;
        ok &= check(missing, ignore ? "live missing feed on" : "live missing feed off",
                    true, Code::other_symbol_feed_missing);
        // A stream cannot consume a feed installed for history.
        ok &= check(installed, ignore ? "live installed feed on" : "live installed feed off",
                    true, Code::run_mode_unsupported);
    }
    return ok ? 0 : 1;
}
