#include <pineforge/native_c_api.h>
#include "../runner/report.hpp"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {
#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #condition); \
    std::abort(); \
} } while (false)

enum class Case { Fee, Slippage, Settlement, Opposing, Equity, Sizing, Finite };

struct Run {
    Case which;
    pf_strategy_t host{};
    int bars = 0;
    double mark = 0;

    static int calculate(void* user, const pf_bar_t* bar, const pf_native_decision_v1*) {
        auto& run = *static_cast<Run*>(user);
        ++run.bars;
        if (run.bars == 3 || run.bars == 9) {
            const int marked = strategy_native_marked_equity_v1(run.host, bar->close, &run.mark);
            CHECK(marked == PF_NATIVE_OK);
        }
        const bool enter = run.bars == 1 || (run.which == Case::Opposing && run.bars == 5);
        if (!enter && run.bars != 3 && run.bars != 7) return 0;
        pf_native_request_v1 request{};
        request.struct_size = sizeof request;
        request.version = PF_NATIVE_API_VERSION;
        request.label = enter ? "enter" : "exit";
        request.intent = PF_NATIVE_INTENT_FLATTEN;
        if (enter) {
            request.intent = PF_NATIVE_INTENT_TRANSACT;
            request.intent_value = 2;
        } else if (run.which == Case::Sizing) {
            request.intent = PF_NATIVE_INTENT_SIZED;
            request.size_basis = PF_NATIVE_SIZE_BASIS_EQUITY_FRACTION;
            request.size_time = PF_NATIVE_SIZE_AT_ACCEPTANCE;
            request.intent_value = 0.5;
        }
        std::uint64_t id = 0;
        const int rc = strategy_native_submit_v1(run.host, &request, &id, nullptr);
        if (run.which == Case::Sizing && run.bars == 3) {
            CHECK(rc != PF_NATIVE_OK);
        } else {
            CHECK(rc == PF_NATIVE_OK && id != 0);
            if (run.which == Case::Slippage) {
                const int execution = strategy_native_execute_current_v1(
                    run.host, id, PF_NATIVE_PRICE_AS_PRESENTED, nullptr);
                CHECK(execution == (enter ? PF_NATIVE_EXECUTED_MATCH_REJECTED : PF_NATIVE_EXECUTED_NO_EFFECT));
            }
        }
        return 0;
    }
};

void exercise(Case which) {
    Run run{which};
    pf_native_callbacks_v1 callbacks{};
    callbacks.struct_size = sizeof callbacks;
    callbacks.version = PF_NATIVE_API_VERSION;
    callbacks.user = &run;
    callbacks.on_bar = Run::calculate;
    run.host = strategy_native_host_create_v1(&callbacks);
    CHECK(run.host);
    pf_native_run_spec_v1 spec{};
    spec.struct_size = sizeof spec;
    spec.session_key = "money";
    spec.run_number = 1;
    spec.input_tf = spec.script_tf = "1";
    spec.ticker = spec.basecurrency = "MOCK";
    spec.tickerid = "TEST:MOCK";
    spec.type = "crypto";
    spec.currency = "USD";
    spec.description = spec.volumetype = spec.chart_timezone = "";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.allowed_open_directions = PF_NATIVE_OPEN_DIRECTIONS_BOTH;
    spec.initial_capital = 1024;
    spec.point_value = spec.account_fx = spec.price_tick = 1;
    spec.fee_kind = PF_NATIVE_FEE_CASH_PER_UNIT;
    double last = 3;
    switch (which) {
    case Case::Fee:
        // Two units cost 2 * 2^1023 on each fill, leaving negative infinite equity.
        spec.fee_value = 0x1p1023;
        break;
    case Case::Slippage:
        // Four ticks are 2^1024, so the buy's price and the sale's overflow, one each way.
        spec.price_tick = 0x1p1022;
        spec.slippage_ticks = 4;
        break;
    case Case::Opposing:
        // The second trade retraces the first: +infinity plus -infinity is NaN.
        [[fallthrough]];
    case Case::Settlement:
        // (3 - 1) * 2 * 2^1022 overflows, including the booked profit.
        spec.point_value = 0x1p1022;
        break;
    case Case::Equity:
    case Case::Sizing:
        // 3 * 2^1022 + (2 - 1) * 2 * 2^1021 overflows only on addition.
        // The second order either spends the held units or asks for half this equity.
        spec.initial_capital = 0x1.8p1023;
        spec.point_value = 0x1p1021;
        last = 2;
        break;
    case Case::Finite:
        // (3 - 1) * 2 less two fees of 2 * 0.25 = 3.
        spec.fee_value = 0.25;
        break;
    }
    pf_native_run_spec_ext_v1 ext{};
    ext.struct_size = sizeof ext;
    ext.version = PF_NATIVE_API_VERSION;
    ext.present_mask = PF_NATIVE_SPEC_EXT_REPORT;
    ext.report_policy = PF_NATIVE_REPORT_KERNEL_RECORDED;
    const int configured = strategy_configure_native_ext_v1(run.host, &spec, &ext);
    CHECK(configured == PF_NATIVE_OK);
    const int count = which == Case::Opposing ? 9 : 5;
    std::vector<pf_bar_t> tape(count);
    for (int i = 0; i < count; ++i) {
        auto& b = tape[i];
        b.timestamp = 1736121600000LL + i * 60000LL;
        b.open = b.high = b.low = b.close = (i < 2 || i >= 6) ? 1 : last;
        b.volume = 1;
    }
    pf_report_t report{};
    const int rc = strategy_native_run_v1(run.host, tape.data(), count, &report);
    if (which == Case::Sizing) {
        CHECK(std::isinf(run.mark) && run.mark > 0);
        const int status = strategy_last_run_status(run.host);
        const std::string code = strategy_get_last_error_code(run.host);
        const std::string args = strategy_get_last_error_args(run.host);
        CHECK(rc == PF_NATIVE_E_RUN_FAILED && status == 1);
        CHECK(code == "engine_command_value_invalid");
        CHECK(args ==
               R"({"field":"sizing.basis","reason":"nonfinite","stage":"sizing"})");
    } else if (which == Case::Slippage) {
        // The matching refusal spends no units and the run processes every bar.
        CHECK(rc == PF_NATIVE_OK && run.bars == count && report.script_bars_processed == count);
        CHECK(report.total_trades == 0 && report.trades_len == 0 && report.net_profit == 0);
        CHECK(report.equity_curve_len == count && report.equity_curve);
        for (int i = 0; i < count; ++i) CHECK(report.equity_curve[i].equity == spec.initial_capital);
        const auto json = pineforge::live::native_report_json(report);
        CHECK(json.at("trades").items.empty() && json.at("net_profit").value == "0");
    } else {
        const int trades = which == Case::Opposing ? 2 : 1;
        CHECK(rc == PF_NATIVE_OK && run.bars == count && report.script_bars_processed == count);
        CHECK(report.total_trades == trades && report.trades_len == trades && report.trades);
        CHECK(report.equity_curve_len == count && report.equity_curve);
        const auto& trade = report.trades[0];
        CHECK(trade.qty == 2 && trade.is_long && !trade.open_at_end);
        CHECK(report.metrics.all.num_trades == trades && report.metrics.shorts.net_profit == 0);
        const auto json = pineforge::live::native_report_json(report);
        const auto& printed = json.at("trades").items.at(0);
        CHECK(printed.at("qty").value == "2");
        CHECK(trade.entry_price == 1 && trade.exit_price == last);
        if (which == Case::Finite) {
            CHECK(run.mark == 1027.5 && report.equity_curve[4].equity == 1027);
            CHECK(trade.entry_commission == 0.5 && trade.commission == 1);
            CHECK(trade.pnl == 3 && trade.pnl_pct == 120);
            CHECK(std::isfinite(trade.max_runup) && std::isfinite(trade.max_drawdown));
            CHECK(report.net_profit == 3 && report.metrics.all.net_profit == 3);
            CHECK(report.metrics.longs.net_profit == 3 && report.metrics.all.commission_paid == 1);
            CHECK(json.at("net_profit").value == "3" && printed.at("commission").value == "1");
        } else {
            // "an entry's fee counts with its close" (docs/pages/native-engine.md). So with the
            // two units held the curve shows 1024 + (3 - 1) * 2, and no number behind their sale.
            // expectation corrected: no number -> 1028 at the third bar with the fee, because of
            // that sentence.
            const std::size_t first = which == Case::Fee ? 3 : 2;
            CHECK(which != Case::Fee || report.equity_curve[2].equity == 1028);
            CHECK(std::isnan(report.equity_curve[first].equity));
            CHECK(json.at("equity_curve").items.at(first).at("equity").text() == "NaN");
            if (which == Case::Equity) {
                CHECK(std::isinf(run.mark) && run.mark > 0);
                CHECK(trade.pnl == 0x1p1022 && report.net_profit == trade.pnl);
            } else {
                CHECK(std::isnan(trade.pnl) && std::isnan(report.net_profit));
                CHECK(std::isnan(report.metrics.all.net_profit) && std::isnan(report.metrics.longs.net_profit));
                CHECK(json.at("net_profit").text() == "NaN" && printed.at("pnl").text() == "NaN");
            }
            if (which == Case::Fee) {
                CHECK(std::isinf(run.mark) && run.mark < 0);
                CHECK(std::isnan(trade.commission) && printed.at("commission").text() == "NaN");
            }
            if (which == Case::Opposing) {
                CHECK(std::isnan(run.mark) && std::isnan(report.trades[1].pnl));
                CHECK(report.trades[1].entry_price == 3 && report.trades[1].exit_price == 1);
                CHECK(report.metrics.all.num_wins == 1 && report.metrics.all.num_losses == 1);
            }
        }
    }
    strategy_native_report_free_v1(&report);
    strategy_native_host_free(run.host);
}
} // namespace

int main(int argc, char** argv) {
    const std::array<std::pair<const char*, Case>, 7> cases{{
        {"finite", Case::Finite}, {"fee", Case::Fee}, {"slippage", Case::Slippage},
        {"settlement", Case::Settlement}, {"opposing", Case::Opposing},
        {"equity", Case::Equity}, {"sizing", Case::Sizing}}};
    int ran = 0;
    for (const auto& [name, which] : cases) {
        if (argc == 1 || (argc == 2 && std::string(argv[1]) == name)) {
            exercise(which);
            ++ran;
        }
    }
    return ran ? 0 : 2;
}
