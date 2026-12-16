#include "l4c_native_route_guard.hpp"
#define PineStrategyHost PineNativeHost
#define signed_position_size live_position_size
#include "oracle_fixture_config_shim.hpp"

#include <pineforge/pending_order_mirror.hpp>

#include <cstdio>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using namespace pineforge;

namespace {
int failed = 0;
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); ++failed; } } while (0)
const double nan = std::numeric_limits<double>::quiet_NaN();

void rejects(const std::function<void()>& f) {
    bool rejected = false;
    try { f(); } catch (const std::invalid_argument&) { rejected = true; }
    CHECK(rejected);
}

void value_contract() {
    const auto open = BirthCursor::point(BirthCursorDomain::HistoricalPath, 0, 4);
    const auto close = BirthCursor::point(BirthCursorDomain::HistoricalPath, 3, 4);
    const auto segment = BirthCursor::segment(BirthCursorDomain::HistoricalPath, 1, 4);
    const auto first = OrderBirth::fill_evaluation(2, 120000, open, 100, 7, 7, 1);
    const auto terminal = OrderBirth::fill_evaluation(2, 120000, close, 100, 9, 9, 3);
    CHECK(first.from_fill());
    CHECK(!first.at_terminal_fill());
    CHECK(terminal.at_terminal_fill());
    CHECK(!terminal.cursor().first_point());
    CHECK(terminal.cursor().following_segment() == -1);
    CHECK(first.cursor_price() == terminal.cursor_price());
    CHECK(first.cursor().index() != terminal.cursor().index());
    CHECK(first.cause() == OrderBirthCause::FillEvaluation);
    CHECK(first.bar() == 2);
    CHECK(first.timestamp() == 120000);
    CHECK(first.cursor().domain() == BirthCursorDomain::HistoricalPath);
    CHECK(first.cursor().position() == BirthCursorPosition::Point);
    CHECK(first.cursor().index() == 0);
    CHECK(first.cursor().count() == 4);
    CHECK(first.first_fill() == 7);
    CHECK(first.last_fill() == 7);
    CHECK(first.evaluation_ordinal() == 1);
    CHECK(first.cursor().first_point());
    CHECK(!first.cursor().terminal_point());
    CHECK(segment.domain() == BirthCursorDomain::HistoricalPath);
    CHECK(segment.position() == BirthCursorPosition::Segment);
    CHECK(segment.index() == 1);
    CHECK(segment.count() == 4);
    CHECK(segment.following_segment() == 1);
    CHECK(!segment.first_point());
    CHECK(!segment.terminal_point());
    const auto batch = OrderBirth::fill_evaluation(2, 120000, open, 100, 10, 12, 1);
    CHECK(batch.first_fill() == 10);
    CHECK(batch.last_fill() == 12);
    CHECK(batch.evaluation_ordinal() == 1);
    const auto copied = batch;
    CHECK(copied.first_fill() == batch.first_fill());
    CHECK(copied.last_fill() == batch.last_fill());
    CHECK(copied.cursor().index() == batch.cursor().index());
    CHECK(copied.timestamp() == batch.timestamp());
    CHECK(copied.cause() == OrderBirthCause::FillEvaluation);
    CHECK(copied.bar() == 2);
    CHECK(copied.cursor_price() == 100);
    const auto chart = OrderBirth::chart_evaluation(4, 240000);
    CHECK(!chart.from_fill());
    CHECK(chart.cause() == OrderBirthCause::ChartEvaluation);
    CHECK(chart.bar() == 4);
    CHECK(chart.timestamp() == 240000);
    const auto direct = OrderBirth::direct_command(-1, 7);
    CHECK(!direct.from_fill());
    CHECK(direct.cause() == OrderBirthCause::DirectCommand);
    CHECK(direct.bar() == -1);
    CHECK(direct.timestamp() == 7);
    CHECK(!direct.at_terminal_fill());
    CHECK(direct.first_fill() == 0);
    rejects([&] { OrderBirth::fill_evaluation(2, 0, open, 100, 0, 1, 1); });
    rejects([&] { OrderBirth::fill_evaluation(2, 0, open, 100, 3, 2, 1); });
    rejects([&] { OrderBirth::fill_evaluation(2, 0, open, 100, 1, 1, 0); });
    rejects([&] { OrderBirth::fill_evaluation(2, 0, open, nan, 1, 1, 1); });
    rejects([&] { OrderBirth::fill_evaluation(2, 0, BirthCursor{}, 100, 1, 1, 1); });
    rejects([&] { BirthCursor::point(BirthCursorDomain::HistoricalPath, 4, 4); });
    rejects([&] { BirthCursor::point(BirthCursorDomain::HistoricalPath, 0, 3); });
    rejects([&] { BirthCursor::segment(BirthCursorDomain::HistoricalPath, 3, 4); });
    rejects([&] { BirthCursor::point(BirthCursorDomain::None, 0, 4); });
}

class BirthRoute final : public pineforge::source::PineStrategyHost {
public:
    BirthRoute() {
        initial_capital_ = 100000;
        calc_on_order_fills_ = true;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1;
        pyramiding_ = 10;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry("E", true, nan, nan, 1);
        if (bar_index_ == 1 && !issued_) {
            issued_ = true;
            strategy_entry("W", true, nan, nan, 1);
            strategy_exit("X", "E", 110, 95);
            rows = l4c_pending_orders();
            at_issue = current_execution_point();
            fill_reply = adapter_.fixture_coof_recalc_active();
            fills = broker_fill_event_seq_;
        }
    }
    bool issued_ = false;
    std::optional<NativeCurrentPointView> at_issue;
    bool fill_reply = false;
    std::uint64_t fills = 0;
    std::vector<pineforge::source::L4cPendingOrder> rows;
};

void public_projection_contract() {
    BirthRoute route;
    const Bar bars[] = {{100,100,100,100,1,0}, {100,110,95,108,1,60000},
                        {108,109,107,108,1,120000}};
    route.run(bars, 3);
    CHECK(route.last_error().empty());
    CHECK(route.issued_);
    CHECK(!route.rows.empty());
    if (route.rows.empty()) return;
    const auto* entry = &route.rows.front();
    for (const auto& row : route.rows) if (row.id == "W") entry = &row;
    CHECK(entry->id == "W");
    CHECK(route.fill_reply);
    // Derived from rule 3 (machine play); no TradingView reading; probe row.
    CHECK(route.at_issue && route.at_issue->decision.coordinate.interval_index == 1);
    // Derived from rule 3 (machine play); no TradingView reading; probe row.
    CHECK(route.at_issue && route.at_issue->decision.coordinate.open_ms == 60000);
    // Derived from rule 3 (machine play); no TradingView reading; probe row.
    CHECK(route.at_issue && route.at_issue->decision.coordinate.path_phase == NativePathPhase::Open);
    // Derived from rule 3 (machine play); no TradingView reading; probe row.
    CHECK(route.fills == 1);
    // Derived from rule 4 (machine play): with one long lot below the cap of ten, W buys its requested unit.
    CHECK(entry->qty == 1);
    bool found_exit = false;
    for (const auto& row : route.rows) if (row.id == "X" && row.from_entry == "E") found_exit = true;
    CHECK(found_exit);
}

// Ported from the retired test_order_birth_provenance.cpp (the first callback of
// DirectCascade and ProducerOrigins): orders placed in the evaluation after the
// first fill carry that fill's birth at the bar's opening point, and an order
// placed in the bar's chart evaluation carries no fill.
class FillBirthRoute final : public pineforge::source::PineStrategyHost {
public:
    FillBirthRoute() {
        initial_capital_ = 100000;
        calc_on_order_fills_ = true;
        default_qty_type_ = QtyType::FIXED;
        default_qty_value_ = 1;
        pyramiding_ = 10;
    }
    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) { strategy_entry("seed", true, nan, nan, 1); return; }
        if (bar_index_ != 1) return;
        strategy_entry("witness-" + std::to_string(calls.size()), true, 1, nan, 1);
        if (calls.empty()) {
            strategy_order("raw", true, 1, 1);
            strategy_exit("exit", "seed", nan, 1);
        }
        if (calls.empty()) {
            first = current_execution_point();
            first_reply = adapter_.fixture_coof_recalc_active();
            fills = broker_fill_event_seq_;
        }
        last_reply = adapter_.fixture_coof_recalc_active();
        last_fills = broker_fill_event_seq_;
        calls.push_back(l4c_pending_orders());
    }
    std::vector<std::vector<pineforge::source::L4cPendingOrder>> calls;
    std::optional<NativeCurrentPointView> first;
    bool first_reply = false, last_reply = false;
    std::uint64_t fills = 0, last_fills = 0;
};

const pineforge::source::L4cPendingOrder* row_named(
        const std::vector<pineforge::source::L4cPendingOrder>& rows, const std::string& id) {
    for (const auto& row : rows) if (row.id == id) return &row;
    return nullptr;
}

void fill_and_chart_births() {
    const Bar bars[] = {{100, 101, 99, 100, 1, 0}, {100, 110, 95, 108, 1, 60000}};
    FillBirthRoute route;
    route.run(bars, 2);
    CHECK(route.last_error().empty());
    CHECK(route.calls.size() >= 2);
    if (route.calls.size() < 2) return;
    for (const char* id : {"witness-0", "raw", "exit"}) {
        const auto* row = row_named(route.calls.front(), id);
        CHECK(row != nullptr);
        if (!row) continue;
        CHECK(route.first_reply && route.fills > 0);
        // Derived from rule 3 (machine play); no TradingView reading; probe row.
        CHECK(route.fills == 1);
        CHECK(route.first && route.first->decision.coordinate.provenance == NativePriceProvenance::ModeledOHLCOpen);
        CHECK(route.first && route.first->decision.coordinate.path_phase == NativePathPhase::Open);
        CHECK(route.first && route.first->decision.coordinate.interval_index == 1
              && route.first->decision.coordinate.open_ms == 60000 && route.first->price == 100);
    }
    const std::string last = "witness-" + std::to_string(route.calls.size() - 1);
    const auto* chart = row_named(route.calls.back(), last);
    CHECK(chart != nullptr);
    CHECK(chart && !route.last_reply);
    CHECK(chart && route.last_fills == route.fills);
}

} // namespace

int main() {
    value_contract();
    public_projection_contract();
    fill_and_chart_births();
    std::printf("order birth provenance: %d failure(s)\n", failed);
    return failed ? 1 : 0;
}
