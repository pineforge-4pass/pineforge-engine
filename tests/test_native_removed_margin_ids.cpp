// SPDX-License-Identifier: Apache-2.0
// The five margin field ids 2.0.0 removed are refused by name.
//
// Ids 46, 48, 49, 50 and 51 of pf_native_spec_field_t (margin_sizing,
// margin_min_units, margin_check, margin_equity_basis, margin_level_base)
// name margin settings 2.0.0 removed. The Pine adapter's run-spec refusal,
// the one PineExecutionAdapter::project throws for the field the kernel's
// validation names, says so: "<name> was removed in 2.0.0", with the code and
// argument the field has always carried. Id 47 (margin_call_multiple, in 1.x
// margin_shortfall_multiple) is live and keeps the general diagnostic.

#include <pineforge/native_run_spec.hpp>
#include <pineforge/run_failure.hpp>

#include "../src/source/pine_run_failure.hpp"

#include <cstdio>
#include <stdexcept>
#include <string>

namespace {

using pineforge::NativeRunSpecField;

static_assert(static_cast<int>(NativeRunSpecField::MarginSizing) == 46, "margin_sizing id");
static_assert(static_cast<int>(NativeRunSpecField::MarginCallMultiple) == 47,
              "margin_call_multiple id");
static_assert(static_cast<int>(NativeRunSpecField::MarginMinUnits) == 48, "margin_min_units id");
static_assert(static_cast<int>(NativeRunSpecField::MarginCheck) == 49, "margin_check id");
static_assert(static_cast<int>(NativeRunSpecField::MarginEquityBasis) == 50,
              "margin_equity_basis id");
static_assert(static_cast<int>(NativeRunSpecField::MarginLevelBase) == 51, "margin_level_base id");

int failures = 0;

void expect_equal(const std::string& row, const char* what, const std::string& got,
                  const std::string& want) {
    if (got == want) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s %s\n  got:  %s\n  want: %s\n", row.c_str(), what, got.c_str(),
                 want.c_str());
}

void expect_refusal(NativeRunSpecField field, const char* code, const char* args,
                    const std::string& text) {
    const std::string row = "field " + std::to_string(static_cast<int>(field));
    try {
        pineforge::source::refuse_run_spec_field(field);
    } catch (const std::logic_error& error) {
        const pineforge::RunFailureValue value = pineforge::classify_run_failure(error);
        expect_equal(row, "code", pineforge::run_failure_code_name(value.code), code);
        expect_equal(row, "args", value.args ? *value.args : std::string("{}"), args);
        expect_equal(row, "message", error.what(), text);
        return;
    } catch (...) {
        ++failures;
        std::fprintf(stderr, "FAIL %s: refused with another exception type\n", row.c_str());
        return;
    }
}

}  // namespace

int main() {
    using F = NativeRunSpecField;
    expect_refusal(F::MarginSizing, "strategy_settings_rejected", R"({"field":"margin_sizing"})",
                   "margin_sizing was removed in 2.0.0");
    expect_refusal(F::MarginMinUnits, "strategy_settings_rejected",
                   R"({"field":"margin_min_units"})", "margin_min_units was removed in 2.0.0");
    expect_refusal(F::MarginCheck, "strategy_settings_rejected", R"({"field":"margin_check"})",
                   "margin_check was removed in 2.0.0");
    expect_refusal(F::MarginEquityBasis, "strategy_settings_rejected",
                   R"({"field":"margin_equity_basis"})",
                   "margin_equity_basis was removed in 2.0.0");
    expect_refusal(F::MarginLevelBase, "strategy_settings_rejected",
                   R"({"field":"margin_level_base"})", "margin_level_base was removed in 2.0.0");
    // The live neighbour keeps the general diagnostic.
    expect_refusal(F::MarginCallMultiple, "strategy_settings_rejected",
                   R"({"field":"margin_call_multiple"})",
                   "Pine adapter produced invalid native run spec field margin_call_multiple");
    if (failures != 0) {
        std::fprintf(stderr, "test_native_removed_margin_ids: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("test_native_removed_margin_ids: 6 refusals checked\n");
    return 0;
}
