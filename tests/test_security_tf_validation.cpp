// Tests for BacktestEngine::validate_security_timeframes — the matrix
// of accept/reject across HTF, LTF, same-TF, invalid-literal cases.
//
// Style: cassert + plain int main() to match other engine tests.
#include <cassert>
#include <iostream>
#include <string>
#include <vector>

#include <pineforge/engine.hpp>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

// Keep these assertions live in Release, where the repository's CMake flags
// define NDEBUG for test executables.
#undef NDEBUG
#include <cassert>

using namespace pineforge;

namespace {

// Subclass exposing register_security{,_lower_tf}_eval (protected in
// the base) so each test can wire up exactly one security with the
// timeframe combo under test.
struct ValidationHarness : public pineforge::source::PineStrategyHost {
    std::size_t publications = 0;
    void on_source_bar(const Bar&) override {}
    void evaluate_security(int, const Bar&, bool publish) override {
        if (publish) ++publications;
    }

    void add_security(const std::string& requested_tf,
                      const std::string& input_tf) {
        register_security_eval(0, requested_tf, input_tf, false, false);
    }
    void add_security_lower_tf(const std::string& requested_tf,
                               const std::string& input_tf) {
        register_security_lower_tf_eval(0, requested_tf, input_tf);
    }
    std::size_t evaluator_count() const { return security_eval_states_.size(); }
    std::size_t pine_state_count() const { return pine_security_states_.size(); }
    bool lower_array_requested() const {
        return pine_security_states_.at(0).lower_tf_array_requested;
    }
};

// Drive a tiny run so validate_security_timeframes is invoked through
// the normal engine path and any thrown error is captured as
// last_error(). Returns last_error() (empty on success).
std::string run_with(ValidationHarness& strat,
                     const std::string& input_tf) {
    std::vector<Bar> bars = {
        {10.0, 10.0, 10.0, 10.0, 100.0, 0},
        {11.0, 11.0, 11.0, 11.0, 100.0, 900000},
    };
    strat.run(bars.data(), static_cast<int>(bars.size()),
              input_tf, input_tf, false, 4,
              MagnifierDistribution::ENDPOINTS);
    return strat.last_error();
}

struct RegistrationFailure {
    std::string message;
    RunFailureCode code = RunFailureCode::none;
    std::string args;
};

RegistrationFailure capture_registration_failure(
        ValidationHarness& strat, bool lower_tf_array,
        const std::string& requested_tf, const std::string& input_tf) {
    try {
        if (lower_tf_array) {
            strat.add_security_lower_tf(requested_tf, input_tf);
        } else {
            strat.add_security(requested_tf, input_tf);
        }
    } catch (const std::exception& error) {
        const auto* info = dynamic_cast<const RunFailureInfo*>(&error);
        assert(info != nullptr && "registration failure must carry a run code");
        const auto& value = info->run_failure();
        return {error.what(), info->run_failure_code(),
                value.args ? *value.args : std::string()};
    }
    assert(false && "registration was expected to reject the timeframe");
    return {};
}

void expect_contains(const std::string& haystack, const std::string& needle,
                     const char* label) {
    if (haystack.find(needle) == std::string::npos) {
        std::cerr << label << ": expected error to contain '" << needle
                  << "' but got: '" << haystack << "'\n";
        assert(false);
    }
}

void expect_request_timeframe_failure(
        const std::string& message, RunFailureCode code,
        const std::string& args, const char* api, const char* literal,
        const char* label) {
    if (code != RunFailureCode::request_timeframe_invalid) {
        std::cerr << label << ": expected request_timeframe_invalid, got "
                  << run_failure_code_name(code) << "\n";
        assert(false);
    }
    const std::string expected =
        std::string(api) + ": invalid timeframe literal '" + literal + "'";
    expect_contains(message, expected, label);
    expect_contains(args, std::string("\"api\":\"") + api + "\"", label);
}

// expectation corrected: request_timeframe_invalid, "<api>: invalid timeframe literal 'abc'"
// -> the failure below, because a text that names no period stops the run with these words.
// Recorded on TradingView for "4H".
void expect_no_timeframe(
        const std::string& message, RunFailureCode code,
        const std::string& args, const char* function, const char* literal,
        const char* label) {
    if (code != RunFailureCode::pine_invalid_argument) {
        std::cerr << label << ": expected pine_invalid_argument, got "
                  << run_failure_code_name(code) << "\n";
        assert(false);
    }
    expect_contains(message, std::string("Invalid value of the 'timeframe' argument ('") + literal
                    + "') in the '" + function + "' function.", label);
    expect_contains(args, std::string("\"function\":\"request.") + function + "\"", label);
}

// 1. request.security HTF — accept (60 from 15, ratio 4)
void test_security_htf_accept() {
    ValidationHarness strat;
    strat.add_security("60", "15");
    assert(strat.evaluator_count() == 1);
    assert(strat.pine_state_count() == 1);
    auto err = run_with(strat, "15");
    assert(err.empty() && "HTF request.security should be accepted");
    std::cout << "test_security_htf_accept passed.\n";
}

// expectation corrected: a refusal -> accept, for 2. and 3., because a run without
// bars that fine goes on. Recorded on TradingView where it has no finer bars:
// request.security reads na, request.security_lower_tf gives an empty array.
// 2. request.security finer-than-input — accept, without an evaluation
void test_security_finer_accept() {
    ValidationHarness strat;
    strat.add_security("5", "15");
    auto err = run_with(strat, "15");
    assert(err.empty() && strat.publications == 0);
    std::cout << "test_security_finer_accept passed.\n";
}

// 3. request.security_lower_tf with non-integer divisor — accept, without an element
void test_security_lower_tf_non_divisor_accept() {
    ValidationHarness strat;
    strat.add_security_lower_tf("4", "15");
    assert(strat.evaluator_count() == 1);
    assert(strat.pine_state_count() == 1);
    assert(strat.lower_array_requested());
    auto err = run_with(strat, "15");
    assert(err.empty() && strat.publications == 0);
    std::cout << "test_security_lower_tf_non_divisor_accept passed.\n";
}

// 4. request.security_lower_tf with integer divisor — accept (5 from 15)
void test_security_lower_tf_divisor_accept() {
    ValidationHarness strat;
    strat.add_security_lower_tf("5", "15");
    assert(strat.evaluator_count() == 1);
    assert(strat.pine_state_count() == 1);
    assert(strat.lower_array_requested());
    auto err = run_with(strat, "15");
    assert(err.empty() && "Integer-divisor LTF should be accepted");
    std::cout << "test_security_lower_tf_divisor_accept passed.\n";
}

// 5. request.security_lower_tf with coarser-than-input — reject
void test_security_lower_tf_not_finer_rejected() {
    ValidationHarness strat;
    strat.add_security_lower_tf("60", "15");
    auto err = run_with(strat, "15");
    assert(!err.empty());
    expect_contains(err, "The timeframe must not be longer than the chart's",
                    "test_security_lower_tf_not_finer_rejected");
    std::cout << "test_security_lower_tf_not_finer_rejected passed.\n";
}

// 6. request.security with garbage TF literal — reject with literal.
// We register with input_tf="" so the constructor-time tf_ratio path is
// skipped; validate_security_timeframes (driven from run()) is the
// layer under test here.
void test_security_invalid_literal_rejected() {
    ValidationHarness strat;
    strat.add_security("abc", "");
    assert(strat.evaluator_count() == 1);
    assert(strat.pine_state_count() == 1);
    auto err = run_with(strat, "15");
    const auto value = run_failure_value_of(strat);
    expect_no_timeframe(
        err, value.code, value.args ? *value.args : std::string(),
        "security", "abc", "test_security_invalid_literal_rejected");
    std::cout << "test_security_invalid_literal_rejected passed.\n";
}

// 7. request.security with same TF as input — accept
void test_security_same_tf_accept() {
    ValidationHarness strat;
    strat.add_security("15", "15");
    auto err = run_with(strat, "15");
    assert(err.empty() && "Same-TF request.security should be accepted");
    std::cout << "test_security_same_tf_accept passed.\n";
}

// 8. A known input timeframe owns malformed request literals at registration.
void test_security_invalid_literal_rejected_at_registration() {
    ValidationHarness strat;
    const auto failure =
        capture_registration_failure(strat, false, "abc", "15");
    expect_no_timeframe(
        failure.message, failure.code, failure.args,
        "security", "abc",
        "test_security_invalid_literal_rejected_at_registration");
    assert(strat.evaluator_count() == 0);
    assert(strat.pine_state_count() == 0);
    std::cout << "test_security_invalid_literal_rejected_at_registration passed.\n";
}

// 9. The same registration door maps the numeric parser's out_of_range class.
void test_security_overflow_literal_rejected_at_registration() {
    ValidationHarness strat;
    const char* literal = "999999999999999999999999999999999999999";
    const auto failure =
        capture_registration_failure(strat, false, literal, "15");
    expect_request_timeframe_failure(
        failure.message, failure.code, failure.args,
        "request.security", literal,
        "test_security_overflow_literal_rejected_at_registration");
    assert(strat.evaluator_count() == 0);
    assert(strat.pine_state_count() == 0);
    std::cout << "test_security_overflow_literal_rejected_at_registration passed.\n";
}

// 10. The lower-TF door owns its API identity before scalar delegation.
void test_security_lower_tf_invalid_literal_rejected_at_registration() {
    ValidationHarness strat;
    const auto failure =
        capture_registration_failure(strat, true, "abc", "15");
    expect_no_timeframe(
        failure.message, failure.code, failure.args,
        "security_lower_tf", "abc",
        "test_security_lower_tf_invalid_literal_rejected_at_registration");
    assert(strat.evaluator_count() == 0);
    assert(strat.pine_state_count() == 0);
    std::cout << "test_security_lower_tf_invalid_literal_rejected_at_registration passed.\n";
}

// 11. A lower-TF request whose input is not known defers the same check until
// validate_security_timeframes, before lower-TF capability parsing.
void test_security_lower_tf_invalid_literal_rejected_deferred() {
    ValidationHarness strat;
    strat.add_security_lower_tf("abc", "");
    assert(strat.evaluator_count() == 1);
    assert(strat.pine_state_count() == 1);
    assert(strat.lower_array_requested());
    const auto err = run_with(strat, "15");
    const auto value = run_failure_value_of(strat);
    expect_no_timeframe(
        err, value.code, value.args ? *value.args : std::string(),
        "security_lower_tf", "abc",
        "test_security_lower_tf_invalid_literal_rejected_deferred");
    std::cout << "test_security_lower_tf_invalid_literal_rejected_deferred passed.\n";
}

// 12. Empty requests retain their passthrough behavior.
void test_security_empty_request_passthrough() {
    ValidationHarness strat;
    strat.add_security("", "15");
    assert(strat.evaluator_count() == 1);
    assert(strat.pine_state_count() == 1);
    const auto err = run_with(strat, "15");
    assert(err.empty() && "Empty request.security timeframe should pass through");
    std::cout << "test_security_empty_request_passthrough passed.\n";
}

// 13. Calendar months remain valid for scalar request.security.
void test_security_calendar_month_accept() {
    ValidationHarness strat;
    strat.add_security("M", "15");
    assert(strat.evaluator_count() == 1);
    assert(strat.pine_state_count() == 1);
    const auto err = run_with(strat, "15");
    assert(err.empty() && "Scalar calendar-month request should be accepted");
    std::cout << "test_security_calendar_month_accept passed.\n";
}

// 14. A month is longer than a chart bar of fifteen minutes.
// expectation corrected: refused at registration as an invalid literal -> refused by the run as
// longer than the chart's timeframe, because a month names a timeframe, and a chart of months
// takes it. Recorded on TradingView: a chart of five minutes refuses ten.
void test_security_lower_tf_calendar_month_rejected() {
    ValidationHarness strat;
    strat.add_security_lower_tf("M", "15");
    const auto err = run_with(strat, "15");
    expect_contains(err, "requested timeframe 'M' must be finer than script timeframe '15'",
                    "test_security_lower_tf_calendar_month_rejected");
    std::cout << "test_security_lower_tf_calendar_month_rejected passed.\n";
}

// A daily bar holds no hourly bar: the array has the hours that were handed in, or none.
void test_security_lower_tf_missing_feed() {
    const Bar daily{1, 1, 1, 1, 24, 1'704'067'200'000};
    std::vector<Bar> hourly;
    for (int i = 0; i < 24; ++i) {
        hourly.push_back({1, 1, 1, 1, 1, daily.timestamp + i * 3'600'000});
    }

    ValidationHarness supplied;
    supplied.add_security_lower_tf("60", "1D");
    const bool installed = supplied.set_aux_security_feed(
        hourly.data(), static_cast<int>(hourly.size()), "60");
    assert(installed);
    supplied.run(&daily, 1, "1D", "1D");
    assert(supplied.last_run_status() == 0 && supplied.last_error().empty());
    assert(supplied.publications == hourly.size());

    ValidationHarness missing;
    missing.add_security_lower_tf("60", "1D");
    missing.run(&daily, 1, "1D", "1D");
    // expectation corrected: other_symbol_feed_missing -> no failure and no element (see 2.).
    assert(missing.last_run_status() == 0 && missing.last_error().empty());
    assert(missing.publications == 0);
}

}  // namespace

int main() {
    test_security_htf_accept();
    test_security_finer_accept();
    test_security_lower_tf_non_divisor_accept();
    test_security_lower_tf_divisor_accept();
    test_security_lower_tf_not_finer_rejected();
    test_security_invalid_literal_rejected();
    test_security_same_tf_accept();
    test_security_invalid_literal_rejected_at_registration();
    test_security_overflow_literal_rejected_at_registration();
    test_security_lower_tf_invalid_literal_rejected_at_registration();
    test_security_lower_tf_invalid_literal_rejected_deferred();
    test_security_empty_request_passthrough();
    test_security_calendar_month_accept();
    test_security_lower_tf_calendar_month_rejected();
    test_security_lower_tf_missing_feed();
    std::cout << "All test_security_tf_validation tests passed.\n";
    return 0;
}
