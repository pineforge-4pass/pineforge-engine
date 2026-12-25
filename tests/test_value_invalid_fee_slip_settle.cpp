// A fee overflow leaves the fill in the book. For finite inputs compare
// the exact bits of the amounts used to size and settle.
#include <pineforge/native_c_api.h>
#include <pineforge/run_failure.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace pineforge::internal {
void set_fused_settlement(bool) noexcept;
}

namespace {
int checks = 0;
int failures = 0;
const char* selected = nullptr;
const char* active_row = "";

void check(bool ok, const char* expression, int line) {
    ++checks;
    if (ok) return;
    ++failures;
    std::fprintf(stderr, "FAIL %s line %d: %s\n", active_row, line, expression);
}
#define CHECK(expression) check(static_cast<bool>(expression), #expression, __LINE__)

bool row(const char* name) {
    active_row = name;
    return !selected || std::strcmp(selected, name) == 0;
}

std::uint64_t bits(double value) {
    std::uint64_t result = 0;
    std::memcpy(&result, &value, sizeof result);
    return result;
}

const double infinity = std::numeric_limits<double>::infinity();
const double nan = std::numeric_limits<double>::quiet_NaN();

struct FixtureScope {
    explicit FixtureScope(bool fused) { pineforge::internal::set_fused_settlement(fused); }
    ~FixtureScope() { pineforge::internal::set_fused_settlement(true); }
};

std::vector<pf_bar_t> bars(double price = 100.0) {
    std::vector<pf_bar_t> tape(40);
    for (std::size_t i = 0; i < tape.size(); ++i) {
        tape[i].timestamp = static_cast<std::int64_t>(i) * 300000;
        tape[i].open = price;
        tape[i].high = price;
        tape[i].low = price;
        tape[i].close = price;
        tape[i].volume = 1.0;
    }
    return tape;
}

pf_native_run_spec_v1 spec() {
    pf_native_run_spec_v1 out{};
    out.struct_size = sizeof out;
    out.session_key = "en132-g2";
    out.run_number = 1;
    out.input_tf = out.script_tf = "5";
    out.ticker = "MOCK";
    out.tickerid = "TEST:MOCK";
    out.type = "crypto";
    out.currency = "USD";
    out.basecurrency = "MOCK";
    out.description = out.volumetype = out.chart_timezone = "";
    out.timezone = "UTC";
    out.session = "24x7";
    out.initial_capital = 10000.0;
    out.point_value = out.account_fx = 1.0;
    out.price_tick = 0.01;
    out.allowed_open_directions = 3;
    return out;
}

struct Script {
    pf_strategy_t host = nullptr;
    bool current = false;
    bool ten_digits = false; // the run counts its money in ten digits
    bool invalid_terms = false;
    bool invalid_excursion = false;
    bool preview = false;
    double quantity = 1.0;
    int calculations = 0;
    int commands = 0;
    int terms_calls = 0;
    int first_result = PF_NATIVE_OK;
    int excursions = 0;
};

int submit(Script& script, std::uint32_t intent, double units, const char* label) {
    pf_native_request_v1 request{};
    request.struct_size = sizeof request;
    request.version = PF_NATIVE_API_VERSION;
    request.intent = intent;
    request.intent_value = units;
    request.label = label;
    std::uint64_t handle = 0;
    const int result = strategy_native_submit_v1(script.host, &request, &handle, nullptr);
    CHECK(result == PF_NATIVE_OK);
    CHECK(handle != 0);
    if (result != PF_NATIVE_OK) return result;
    ++script.commands;
    if (script.current) {
        return strategy_native_execute_current_v1(
            script.host, handle, PF_NATIVE_PRICE_AS_PRESENTED, nullptr);
    }
    return result;
}

int on_bar(void* user, const pf_bar_t*, const pf_native_decision_v1*) {
    auto& script = *static_cast<Script*>(user);
    ++script.calculations;
    if (script.calculations == 1) {
        script.first_result = submit(script, PF_NATIVE_INTENT_TRANSACT, script.quantity, "entry");
    } else if (script.calculations == 4) {
        submit(script, PF_NATIVE_INTENT_FLATTEN, 0.0, "close");
    }
    return 0;
}

int terms(void* user, const pf_native_terms_view_v1*, pf_native_terms_v1* out) {
    auto& script = *static_cast<Script*>(user);
    ++script.terms_calls;
    if (!script.invalid_terms) return PF_NATIVE_ANSWER_DEFAULT;
    out->resolved_price = infinity;
    return PF_NATIVE_ANSWER_PROVIDED;
}

int excursion(void* user, const pf_native_lot_excursion_v1*, double* up, double* down) {
    auto& script = *static_cast<Script*>(user);
    ++script.excursions;
    *up = script.invalid_excursion ? infinity : 0.0;
    *down = 0.0;
    return PF_NATIVE_ANSWER_PROVIDED;
}

struct Outcome {
    int rc = 0;
    int status = 0;
    std::string code;
    std::string args;
    std::vector<pf_trade_t> trades;
    std::vector<pf_native_event_v1> events;
    double net_profit = 0.0;
};

void read_failure(Outcome& out, pf_strategy_t host) {
    const char* code = strategy_get_last_error_code(host);
    const char* args = strategy_get_last_error_args(host);
    CHECK(code != nullptr);
    CHECK(args != nullptr);
    out.code = code ? code : "";
    out.args = args ? args : "";
    out.status = strategy_last_run_status(host);
}

Outcome run(Script& script, const pf_native_run_spec_v1& configuration,
            const std::vector<pf_bar_t>& tape) {
    pf_native_callbacks_v1 callbacks{};
    callbacks.struct_size = sizeof callbacks;
    callbacks.version = PF_NATIVE_API_VERSION;
    callbacks.user = &script;
    callbacks.on_bar = on_bar;
    callbacks.on_execution_terms = terms;
    if (script.invalid_excursion || script.preview) callbacks.on_lot_excursion = excursion;
    script.host = strategy_native_host_create_v1(&callbacks);
    Outcome out;
    CHECK(script.host != nullptr);
    if (!script.host) { out.rc = PF_NATIVE_E_HANDLE; return out; }
    pf_native_run_spec_ext_v1 ext{};
    ext.struct_size = sizeof ext;
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_TEN_DIGIT_MONEY;
    ext.ten_digit_money = script.ten_digits;
    CHECK(strategy_configure_native_ext_v1(script.host, &configuration, &ext) == PF_NATIVE_OK);
    pf_report_t report{};
    out.rc = strategy_native_run_v1(script.host, tape.data(), static_cast<int>(tape.size()), &report);
    read_failure(out, script.host);
    out.net_profit = report.net_profit;
    if (report.total_trades > 0) {
        CHECK(report.trades != nullptr);
        if (report.trades) out.trades.assign(report.trades, report.trades + report.total_trades);
    }
    pf_native_event_v1 events[128]{};
    const int count = strategy_native_events_v1(script.host, 0, events, 128);
    CHECK(count >= 0);
    if (count > 0) out.events.assign(events, events + count);
    strategy_native_report_free_v1(&report);
    strategy_native_host_free(script.host);
    script.host = nullptr;
    return out;
}

void expect_g(const Outcome& out, const char* field, const char* stage, const char* reason) {
    CHECK(out.rc != PF_NATIVE_OK);
    CHECK(out.status != 0);
    CHECK(out.code == "engine_command_value_invalid");
    const std::string expected = std::string("{\"field\":\"") + field
        + "\",\"reason\":\"" + reason + "\",\"stage\":\"" + stage + "\"}";
    CHECK(out.args == expected);
    CHECK(out.trades.empty());
    CHECK(pineforge::run_failure_code_class(pineforge::RunFailureCode::engine_command_value_invalid)
          == pineforge::RunFailureClass::engine_fault);
    CHECK(!pineforge::run_failure_code_retryable(pineforge::RunFailureCode::engine_command_value_invalid));
}

void fee_abi_overflow() {
    // Ordinary next-bar fills, and orders executed at once behind a preview.
    struct Case { const char* name; bool fused; bool current = false; };
    const Case cases[] = {
        {"d6_11_modeled_staged", false},
        {"d6_11_modeled_fused", true},
        {"d6_11_current_ticket_staged", false, true},
        {"d6_11_current_ticket_fused", true, true}
    };
    for (const auto& test : cases) {
        if (!row(test.name)) continue;
        FixtureScope scope(test.fused);
        Script script;
        script.quantity = 2.0;
        script.current = script.preview = test.current;
        auto configuration = spec();
        configuration.fee_kind = PF_NATIVE_FEE_CASH_PER_UNIT;
        configuration.fee_value = std::numeric_limits<double>::max();
        // Two units times the largest finite charge overflow on both fills.
        const auto out = run(script, configuration, bars());
        CHECK(out.rc == PF_NATIVE_OK && out.status == 0 && out.code.empty() && out.args.empty());
        CHECK(script.commands == 2 && script.calculations == 40);
        CHECK(out.trades.size() == 1 && std::isnan(out.net_profit));
        if (out.trades.size() == 1) {
            const auto& trade = out.trades[0];
            CHECK(trade.entry_price == 100 && trade.exit_price == 100 && trade.qty == 2);
            CHECK(trade.is_long && !trade.open_at_end);
            CHECK(std::isnan(trade.commission) && std::isnan(trade.pnl));
        }
    }
}

void current_and_candidate_prices() {
    if (row("d6_13_current_nonfinite")) {
        FixtureScope scope(true);
        Script script;
        script.current = script.invalid_terms = true;
        expect_g(run(script, spec(), bars()), "slippage.fill_price", "slippage", "nonfinite");
        CHECK(script.terms_calls > 0);
    }
    if (row("d6_12_candidate_keep")) {
        FixtureScope scope(true);
        Script script;
        script.invalid_terms = true;
        const auto out = run(script, spec(), bars());
        CHECK(out.rc == PF_NATIVE_OK);
        CHECK(out.status == 0);
        CHECK(out.code.empty());
        CHECK(out.trades.empty());
        int rejects = 0;
        int applied = 0;
        for (const auto& event : out.events) {
            if (event.kind == PF_NATIVE_EVENT_MATCH_REJECTED) {
                ++rejects;
                CHECK(event.reason == PF_NATIVE_MATCH_REJECT_NONPOSITIVE_PRICE);
            }
            if (event.kind == PF_NATIVE_EVENT_APPLIED) ++applied;
        }
        CHECK(rejects > 0);
        CHECK(applied == 0);
    }
    if (row("d6_13_current_slippage_overflow")) {
        FixtureScope scope(true);
        Script script;
        script.current = true;
        auto configuration = spec();
        configuration.price_tick = std::numeric_limits<double>::max();
        configuration.slippage_ticks = 2;
        // Two ticks at the largest double overflow in either direction.
        const auto out = run(script, configuration, bars(1.0));
        CHECK(out.rc == PF_NATIVE_OK && out.code.empty() && script.calculations == 40); // moved: an overflow carries on and prints absent
        CHECK(script.first_result == PF_NATIVE_EXECUTED_MATCH_REJECTED);
        CHECK(out.trades.empty() && out.net_profit == 0); // moved: an overflow carries on and prints absent
    }
    if (row("d6_13_current_sell_slippage_overflow")) {
        FixtureScope scope(true);
        Script script;
        script.current = true;
        script.quantity = -1;
        auto configuration = spec();
        // The sale reaches the resolver: (0 - 4) * 2^1022 overflows at execution.
        configuration.price_tick = 0x1p1022;
        configuration.slippage_ticks = 4;
        const auto out = run(script, configuration, bars(17.0));
        CHECK(out.rc == PF_NATIVE_OK && out.code.empty() && script.calculations == 40); // moved: an overflow carries on and prints absent
        CHECK(script.first_result == PF_NATIVE_EXECUTED_MATCH_REJECTED);
        CHECK(script.commands == 2 && script.terms_calls == 1); // moved: an overflow carries on and prints absent
        CHECK(out.trades.empty() && out.net_profit == 0); // moved: an overflow carries on and prints absent
    }
    if (row("d6_13_current_slippage_bits")) {
        FixtureScope scope(true);
        Script script;
        script.current = true;
        auto configuration = spec();
        configuration.price_tick = 0.1;
        configuration.slippage_ticks = 1;
        const auto out = run(script, configuration, bars(100.0));
        CHECK(out.rc == PF_NATIVE_OK);
        CHECK(out.status == 0);
        CHECK(out.code.empty());
        CHECK(out.trades.size() == 1);
        if (out.trades.size() == 1) {
            // expectation corrected: 100.10000000000001 -> 100.1, because without a price grid a fill
            // is "the raw modeled one plus the slippage", 100 + 0.1, and not 1001 * 0.1
            // (docs/pages/native-engine.md, "Price grid"), as in 1.16.0.
            const double expected_double = 0x1.9066666666666p+6;
            const double price = out.trades.front().entry_price;
            CHECK(price == expected_double);
        }
    }
}

void finite_fee_slippage_bits() {
    if (!row("d6_11_13_finite_bits")) return;
    for (const std::uint32_t fee_kind : {0u, 1u, 2u}) {
        for (const bool current : {false, true}) {
            auto configuration = spec();
            configuration.fee_kind = fee_kind;
            configuration.fee_value = fee_kind == 0 ? 0.07 : 0.03125;
            configuration.slippage_ticks = 3;
            configuration.price_tick = 0.03;
            const double price = 97.13;
            const double quantity = 1.234567;
            // expectation corrected: 97.23 and 97.05 -> 97.22 and 97.04, because `None` "rounds nothing"
            // (docs/pages/native-engine.md, "Price grid"): 97.13 is not moved to a tick of 0.03 before
            // the three ticks of slippage. Both sums are 1.16.0's.
            const double entry = price + 3 * 0.03;
            const double exit = price - 3 * 0.03;
            // Rule 6c cuts each double to ten significant digits, half up, first per unit and then for the fill.
            // At entry, one unit pays 97.22 * 0.07 / 100 = 0.068054. Times 1.234567 that is 0.084017222618,
            // 0.08401722262 after the cut. At exit, one unit pays 97.04 * 0.07 / 100 = 0.067928. Times 1.234567
            // that is 0.083861667176, 0.08386166718 after the cut.
            const auto fee = [&](double fill) {
                if (fee_kind == 0) return fill == entry ? 0.08401722262 : 0.08386166718;
                if (fee_kind == PF_NATIVE_FEE_CASH_PER_EXECUTION) return configuration.fee_value;
                return configuration.fee_value * quantity;
            };
            Outcome fused;
            Outcome staged;
            for (const bool use_fused : {false, true}) {
                FixtureScope scope(use_fused);
                Script script;
                script.current = current;
                script.ten_digits = true;
                script.quantity = quantity;
                auto out = run(script, configuration, bars(price));
                CHECK(out.rc == PF_NATIVE_OK);
                CHECK(out.status == 0);
                CHECK(out.code.empty());
                CHECK(out.trades.size() == 1);
                if (out.trades.size() == 1) {
                    const auto& trade = out.trades.front();
                    CHECK(bits(trade.entry_price) == bits(entry));
                    CHECK(bits(trade.exit_price) == bits(exit));
                    CHECK(bits(trade.qty) == bits(quantity));
                    const double commission = fee(entry) + fee(exit);
                    CHECK(bits(trade.commission) == bits(commission));
                    CHECK(bits(trade.pnl) == bits(((exit - entry) * quantity * 1.0 * 1.0 - fee(entry)) - fee(exit)));
                }
                if (use_fused) fused = std::move(out); else staged = std::move(out);
            }
            CHECK(fused.trades.size() == staged.trades.size());
            CHECK(bits(fused.net_profit) == bits(staged.net_profit));
            if (fused.trades.size() == 1 && staged.trades.size() == 1) {
                const auto& a = fused.trades.front();
                const auto& b = staged.trades.front();
                CHECK(bits(a.pnl_pct) == bits(b.pnl_pct));
                CHECK(bits(a.max_runup) == bits(b.max_runup));
                CHECK(bits(a.max_drawdown) == bits(b.max_drawdown));
            }
        }
    }
}

void fee_evaluation_order_bits() {
    if (!row("d6_11_fee_evaluation_bits")) return;
    for (const bool fused : {false, true}) {
        FixtureScope scope(fused);
        Script script;
        script.ten_digits = true;
        script.quantity = 0.2;
        auto configuration = spec();
        configuration.fee_value = 30.0;
        const double price = 0.1;
        const auto out = run(script, configuration, bars(price));
        CHECK(out.rc == PF_NATIVE_OK);
        CHECK(out.trades.size() == 1);
        // Rule 6c: one unit pays 0.1 * 30 / 100 = 0.03 after the cut to ten significant digits.
        // Multiplying by the size 0.2 gives 0.006 after the second cut. Each side pays 0.006.
        const double side_fee = 0.006;
        if (out.trades.size() == 1) {
            CHECK(bits(out.trades.front().commission) == bits(side_fee + side_fee));
            CHECK(bits(out.trades.front().pnl) == bits((0.0 - side_fee) - side_fee));
        }
    }
}

class SourceScript final : public pineforge::source::PineStrategyHost {
public:
    enum class Mode { Default, RecalcClose, GrossFee, EndlessSlippage };
    explicit SourceScript(Mode selected_mode) : mode(selected_mode) {
        pineforge::source::PineStrategyConfig configuration;
        configuration.initial_capital = 100000.0;
        configuration.default_qty_type = static_cast<int>(pineforge::QtyType::PERCENT_OF_EQUITY);
        configuration.default_qty_value = 10.0;
        configuration.margin_long = configuration.margin_short = 0.0;
        configuration.slippage = mode == Mode::EndlessSlippage ? 2 : 1;
        configuration.calc_on_order_fills = mode == Mode::RecalcClose;
        if (mode == Mode::GrossFee) {
            configuration.process_orders_on_close = true;
            configuration.commission_value = std::numeric_limits<double>::max();
        }
        configure_pine_strategy(configuration);
        strategy_set_syminfo_metadata(this, "qty_step", 0.01);
    }
    Mode mode;
    int calls = 0;
    // Without the fee, the price is the last tick below 2^1024: one more is infinite.
    double tick() const {
        return mode == Mode::GrossFee ? 0.01 : mode == Mode::EndlessSlippage ? 0x1p1023 : 0x1p1000;
    }
    double price() const {
        return mode == Mode::GrossFee ? 100.0 : mode == Mode::EndlessSlippage ? tick() : 16777215 * tick();
    }
    void on_source_bar(const pineforge::Bar& bar) override {
        ++calls;
        if (calls == 1) {
            // A limit opens without slippage. The first slipped fill is the close.
            if (mode == Mode::RecalcClose) strategy_entry("entry", false, bar.close, nan, 1.0);
            else strategy_entry("entry", true);
        } else if (calls == 2 && mode == Mode::RecalcClose) {
            strategy_close("entry");
        } else if (calls == 5) strategy_close_all();
    }
};
} // namespace

// A per-strategy bridge with the public signature, as generated strategies
// provide. Runtime error getters and report freeing are the archive's own.
extern "C" void run_backtest_full(pf_strategy_t handle, pf_bar_t* tape, int n,
        const char* input_tf, const char* script_tf, int magnifier, int samples,
        pf_magnifier_distribution_t distribution, pf_report_t* report) {
    auto& host = *static_cast<SourceScript*>(handle);
    pineforge::SymInfo symbol;
    symbol.ticker = "MOCK";
    symbol.tickerid = "TEST:MOCK";
    symbol.timezone = "UTC";
    symbol.session = "24x7";
    symbol.mintick = host.tick();
    host.run(reinterpret_cast<const pineforge::Bar*>(tape), n, input_tf, script_tf,
             {}, symbol, nullptr, magnifier != 0, samples,
             static_cast<pineforge::MagnifierDistribution>(distribution));
    host.fill_report(reinterpret_cast<pineforge::ReportC*>(report));
}

namespace {
Outcome source_run(SourceScript::Mode mode) {
    SourceScript host(mode);
    auto tape = bars(host.price());
    pf_report_t report{};
    run_backtest_full(&host, tape.data(), static_cast<int>(tape.size()), "5", "5", 0, 4,
                      PF_MAGNIFIER_ENDPOINTS, &report);
    CHECK(host.calls >= static_cast<int>(tape.size()));
    Outcome out;
    read_failure(out, &host);
    out.rc = out.status == 0 ? PF_NATIVE_OK : PF_NATIVE_E_RUN_FAILED;
    if (report.total_trades > 0 && report.trades) {
        out.trades.assign(report.trades, report.trades + report.total_trades);
    }
    strategy_native_report_free_v1(&report);
    return out;
}

// Derived, not recorded: a price or a cost that no double holds is infinite.
void adapter_rows() {
    struct Case { const char* name; SourceScript::Mode mode; std::size_t trades; };
    const Case cases[] = {
        // 10000 over an infinite price is no unit, so there is no order.
        {"d6_14_default_snapshot", SourceScript::Mode::Default, 0},
        // Two ticks of 2^1023 are already infinite, and so is every price with them.
        {"d6_14_endless_slippage", SourceScript::Mode::EndlessSlippage, 0},
        // The close buys one tick up. The trade stays in the list without an exit price.
        {"d6_14_recalc_close", SourceScript::Mode::RecalcClose, 1},
        // One unit costs 100.01 * (1 + fee / 100), again no unit for 10000.
        {"d6_11_adapter_grossed_unit", SourceScript::Mode::GrossFee, 0}
    };
    for (const auto& test : cases) {
        if (!row(test.name)) continue;
        const auto out = source_run(test.mode);
        CHECK(out.rc == PF_NATIVE_OK && out.status == 0 && out.code.empty());
        CHECK(out.trades.size() == test.trades);
        for (const auto& trade : out.trades) CHECK(!trade.is_long && std::isnan(trade.exit_price));
    }
}
} // namespace

int main(int argc, char** argv) {
    if (argc == 2) selected = argv[1];
    fee_abi_overflow();
    current_and_candidate_prices();
    finite_fee_slippage_bits();
    fee_evaluation_order_bits();
    adapter_rows();
    CHECK(checks > 1);
    std::printf("test_value_invalid_fee_slip_settle: %d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
