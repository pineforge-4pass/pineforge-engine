#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t minute = 60'000;
constexpr const char* close_label = "__close__";

struct Fill {
    std::string id;
    double units;
};
struct Lot {
    const char* entry;
    const char* exit;
    double signed_units;
};
struct Case {
    int held;
    int cap;
    bool turn_first;
    std::array<Fill, 3> fills;
    int after;
    std::vector<Lot> trades;
};

const Case cases[] = {
    // Measured on TradingView (2026-12-12): close_all trades the units held at its call.
    {-1, 1, true, {{{"T", 3}, {close_label, 1}, {"A", -6}}}, -3,
     {{"H", "T", -1}, {"T", "A", 2}, {close_label, "A", 1}}},
    // Measured on TradingView (2026-12-12): close_all trades the units held at its call.
    {1, 1, true, {{{"A", 6}, {"T", -3}, {close_label, -1}}}, 3,
     {{"H", "T", 1}, {"A", "T", 2}, {"A", close_label, 1}}},
    // Measured on TradingView (2026-12-12): close_all trades the units held at its call.
    {-1, 2, false, {{{close_label, 1}, {"T", 6}, {"A", -4}}}, 2,
     {{"H", close_label, -1}, {"T", "A", 4}}},
    // Measured on TradingView (2026-12-12): close_all trades the units held at its call.
    {1, 2, false, {{{"A", 4}, {close_label, -1}, {"T", -6}}}, -2,
     {{"H", close_label, 1}, {"A", "T", 4}}},
};

class Host final : public source::PineStrategyHost {
public:
    explicit Host(const Case& row) : row_(row) {
        source::PineStrategyConfig config;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.pyramiding = row.cap;
        config.initial_capital = 50'000;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        set_syminfo_pointvalue(1);
    }

    void on_source_bar(const Bar&) override {
        const bool buy = row_.held > 0;
        if (pine_bar_index() == 0) strategy_entry("H", buy, missing, missing, 1);
        if (pine_bar_index() != 2) return;
        before = physical_position().signed_units;
        if (row_.turn_first) strategy_entry("T", !buy, missing, missing, 2);
        strategy_entry("A", buy, missing, missing, 4);
        strategy_close_all();
        if (!row_.turn_first) strategy_entry("T", !buy, missing, missing, 2);
    }

    double before = missing;
    double submitted_close = missing;
    std::vector<Fill> fills;
    bool at_next_open = true;

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        const auto& order = event.request();
        if (order.label == "H") return;
        // The signed request is fixed even when a previous fill changed sides.
        if (order.label == close_label) {
            if (const auto* count = std::get_if<native_order::Transact>(&order.intent))
                submitted_close = count->signed_units;
        }
        const double direction = event.opened_units != 0 ? event.opened_units : -balance_;
        const double units = std::copysign(event.closed_units + std::abs(event.opened_units),
                                           direction);
        fills.push_back({order.label, units});
        balance_ += units;
        at_next_open = at_next_open && event.interval_index() == 3
            && event.cursor.point.path_phase == NativePathPhase::Open;
    }

    const Case& row_;
    double balance_ = row_.held;
};

bool check(const Case& row) {
    Host host(row);
    std::array<Bar, 5> bars{};
    for (int i = 0; i < 5; ++i)
        bars[i] = {48, 49, 47, 48, 20, (1440 + i) * minute};
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1", false);
    std::cerr << "held " << row.held << (row.turn_first ? " turn first" : " add first");
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.before != row.held
        || host.fills.size() != row.fills.size() || host.closed_trade_count() != row.trades.size()) {
        std::cerr << " NOT COMPARED: status " << host.last_run_status() << " expected 0; error '"
                  << host.last_error() << "' expected ''; held " << host.before << " expected "
                  << row.held << "; fills " << host.fills.size() << " expected " << row.fills.size()
                  << "; trades " << host.closed_trade_count() << " expected " << row.trades.size() << '\n';
        return false;
    }
    const double after = host.physical_position().signed_units;
    bool ok = host.submitted_close == -row.held && host.at_next_open && after == row.after;
    for (std::size_t i = 0; i < row.fills.size(); ++i) {
        const auto& got = host.fills[i];
        const auto& want = row.fills[i];
        if (got.id != want.id || got.units != want.units) {
            std::cerr << "; fill " << i << ' ' << got.id << ' ' << got.units
                      << " expected " << want.id << ' ' << want.units;
            ok = false;
        }
    }
    for (std::size_t i = 0; i < row.trades.size(); ++i) {
        const auto got = host.get_trade(static_cast<int>(i));
        const auto& want = row.trades[i];
        const double units = got.is_long ? got.qty : -got.qty;
        if (got.entry_id != want.entry || got.exit_id != want.exit || units != want.signed_units) {
            std::cerr << "; trade " << i << ' ' << got.entry_id << '/' << got.exit_id << ' '
                      << units << " expected " << want.entry << '/' << want.exit << ' '
                      << want.signed_units;
            ok = false;
        }
    }
    std::cerr << (ok ? " PASS" : " FAIL") << ": signed close " << host.submitted_close
              << " expected " << -row.held << "; next open " << host.at_next_open
              << " expected 1; position " << after << " expected " << row.after << '\n';
    return ok;
}
} // namespace

int main() {
    int failures = 0;
    for (const auto& row : cases) if (!check(row)) ++failures;
    return failures != 0;
}
