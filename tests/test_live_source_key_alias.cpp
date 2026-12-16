// Distinct order ids must survive even when the adapter hashes them alike.
#include <pineforge/native_module.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#ifdef PINEFORGE_TEST_NARROW_SOURCE_KEY
bool narrow_source_keys_match(const std::string& first, const std::string& second);
#endif

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
int failures = 0;
#define CHECK(condition) do { if (!(condition)) { ++failures; \
    std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition); } } while (false)

struct PendingSnapshot {
    int count = -1;
    int copy_status = -1;
    pf_pending_order_v1_t row{};

    void capture(BacktestEngine& engine) {
        const auto strategy = static_cast<pf_strategy_t>(&engine);
        count = strategy_pending_orders_len(strategy);
        copy_status = strategy_pending_order_get(strategy, 0, &row, sizeof row);
    }
};

void check_order(const pf_pending_order_v1_t& row, const std::string& id, double limit, double stop) {
    CHECK(std::string(row.id) == id.substr(0, sizeof row.id - 1));
    CHECK(row.id_truncated == (id.size() >= sizeof row.id));
    CHECK(row.qty == 1.0);
    CHECK(std::isnan(limit) ? std::isnan(row.limit_price) : row.limit_price == limit);
    CHECK(std::isnan(stop) ? std::isnan(row.stop_price) : row.stop_price == stop);
}

// Compare the book on either side of the second call, before either price trades.
void check_pending(BacktestEngine& engine, const PendingSnapshot& before,
                   const std::string& first, const std::string& second, double limit, double stop) {
    const auto strategy = static_cast<pf_strategy_t>(&engine);
    const bool retain = first != second;
    const bool add_limit = std::isfinite(limit);
    const int expected = static_cast<int>(retain) + static_cast<int>(add_limit);
    const int count = strategy_pending_orders_len(strategy);
    if (before.count != 1 || before.copy_status != 0 || count != expected) {
        std::fprintf(stderr, "NOT COMPARED %s/%s: pending before %d/1, copy %d/0, after %d/%d\n",
                     first.c_str(), second.c_str(), before.count, before.copy_status, count, expected);
        ++failures;
        return;
    }
    check_order(before.row, first, limit, stop);
    pf_pending_order_v1_t after{};
    const auto read_order = [&](int index) {
        const int status = strategy_pending_order_get(strategy, index, &after, sizeof after);
        if (status == 0) return true;
        std::fprintf(stderr, "NOT COMPARED %s/%s: pending order %d copy returned %d, expected 0\n",
                     first.c_str(), second.c_str(), index, status);
        ++failures;
        return false;
    };
    if (retain) {
        if (!read_order(0)) return;
        // Compare every public field, including identity, incarnation and
        // quantity receipts, without depending on C struct padding.
        int field_count = 0;
        const auto* fields = strategy_pending_order_layout(&field_count);
        if (!fields || field_count <= 0) {
            std::fprintf(stderr, "NOT COMPARED: pending layout present=%d, fields=%d; expected 1, >0\n",
                         fields != nullptr, field_count);
            ++failures;
            return;
        }
        for (int i = 0; i < field_count; ++i) {
            const auto& field = fields[i];
            const bool in_bounds = field.offset <= sizeof after
                && field.size <= sizeof after - field.offset;
            CHECK(in_bounds);
            if (!in_bounds) continue;
            const bool same = std::memcmp(
                reinterpret_cast<const unsigned char*>(&before.row) + field.offset,
                reinterpret_cast<const unsigned char*>(&after) + field.offset, field.size) == 0;
            if (!same) std::fprintf(stderr, "second id changed pending field %s\n", field.name);
            CHECK(same);
        }
    }
    if (add_limit && read_order(count - 1)) check_order(after, second, 80.0, na);
    CHECK(strategy_pending_order_get(strategy, count, &after, sizeof after) == -1);
}

void check_completed(BacktestEngine& engine, int expected_trades) {
    const auto strategy = static_cast<pf_strategy_t>(&engine);
    CHECK(strategy_last_run_status(strategy) == 0);
    CHECK(std::string(strategy_get_last_error_code(strategy)).empty());
    CHECK(std::string(strategy_get_last_error_args(strategy)).empty());
    CHECK(std::string(strategy_get_last_error(strategy)).empty());
    CHECK(strategy_pending_orders_len(strategy) == 0);
    CHECK(engine.trade_count() == expected_trades);
    CHECK(engine.live_position_size() == 0.0);
    ReportEnvelopeV1 envelope{};
    envelope.metadata.struct_size = sizeof envelope.metadata;
    envelope.metadata.version = 1;
    CHECK(engine.fill_report_envelope_v1(&envelope) == PF_REPORT_MODE_ACCEPTED);
    CHECK(envelope.metadata.complete == 1);
    CHECK(envelope.metadata.trades.logical_count == expected_trades);
    CHECK(envelope.report.total_trades == expected_trades);
    CHECK(envelope.report.trades_len == expected_trades);
    CHECK((envelope.report.trades != nullptr) == (expected_trades != 0));
    BacktestEngine::free_report(&envelope.report);
}

class SourceKeyAliasProbe : public source::PineStrategyHost {
public:
    std::string first = "A";
    std::string second = "E";
    bool use_order = false;
    PendingSnapshot before_second;

    SourceKeyAliasProbe() {
        source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.default_qty_value = 1.0;
        config.pyramiding = 10;
        config.margin_long = config.margin_short = 0.0;
        config.commission_value = 0.0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 1) before_second.capture(*this);
        if (bar_index_ == 0 || bar_index_ == 1) {
            const auto& id = bar_index_ == 0 ? first : second;
            const double limit = bar_index_ == 0 ? 90.0 : 80.0;
            if (use_order) strategy_order(id, true, 1.0, limit);
            else strategy_entry(id, true, limit, na, 1.0);
            if (bar_index_ == 1) check_pending(*this, before_second, first, second, 90.0, na);
        }
        if (bar_index_ == 3) strategy_close_all();
    }
};
} // namespace

PINEFORGE_EXPORT_NATIVE_STRATEGY(SourceKeyAliasProbe);

namespace {
void run_case(const std::string& first, const std::string& second, bool use_order,
              int expected_trades) {
    const auto strategy = strategy_create(nullptr);
    CHECK(strategy != nullptr);
    if (!strategy) return;
    auto* probe = dynamic_cast<SourceKeyAliasProbe*>(static_cast<BacktestEngine*>(strategy));
    CHECK(probe != nullptr);
    if (!probe) { strategy_free(strategy); return; }
    probe->first = first;
    probe->second = second;
    probe->use_order = use_order;
    std::vector<pf_bar_t> bars{
        {100.0, 100.0, 100.0, 100.0, 1.0, 1700000040000LL},
        {100.0, 100.0, 100.0, 100.0, 1.0, 1700000100000LL},
        {90.0, 90.0, 80.0, 80.0, 1.0, 1700000160000LL},
        {80.0, 80.0, 80.0, 80.0, 1.0, 1700000220000LL},
        {80.0, 80.0, 80.0, 80.0, 1.0, 1700000280000LL},
    };
    pf_report_t report{};
    run_backtest_full(strategy, bars.data(), static_cast<int>(bars.size()),
                      "1", "1", 0, 4, PF_MAGNIFIER_ENDPOINTS, &report);
    check_completed(*probe, expected_trades);
    if (!report.trades || report.trades_len != expected_trades
        || report.total_trades != expected_trades) {
        std::fprintf(stderr, "NOT COMPARED %s/%s: got %d rows, total %d, data %d; "
                             "expected %d trades with data\n",
                     first.c_str(), second.c_str(), report.trades_len, report.total_trades,
                     report.trades != nullptr, expected_trades);
        ++failures;
    } else {
        // The open reaches 90 before the low reaches 80. FIFO reports the
        // older lot first, unless the second call replaced the first order.
        for (int i = 0; i < report.trades_len; ++i) {
            const bool older = first != second && i == 0;
            const auto& trade = report.trades[i];
            const char* entry_id = strategy_closed_trade_entry_id(strategy, i);
            CHECK(entry_id && entry_id == (older ? first : second));
            CHECK(trade.entry_bar_index == 2);
            CHECK(trade.exit_bar_index == 4);
            CHECK(trade.open_at_end == 0);
            CHECK(trade.qty == 1.0);
            CHECK(trade.entry_price == (older ? 90.0 : 80.0));
            CHECK(trade.exit_price == 80.0);
            CHECK(trade.pnl == (older ? -10.0 : 0.0));
        }
    }
    report_free(&report);
    strategy_free(strategy);
}

class SourceKeyLookupProbe final : public source::PineStrategyHost {
public:
    PendingSnapshot before_second;

    SourceKeyLookupProbe(const std::string& first, const std::string& second)
        : first_(first), second_(second) {
        source::PineStrategyConfig config;
        config.initial_capital = 100.0;
        config.default_qty_value = 1.0;
        config.pyramiding = 10;
        config.margin_long = config.margin_short = 50.0;
        config.commission_value = 0.0;
        configure_pine_strategy(config);
        set_syminfo_mintick(1.0);
    }

    void on_source_bar(const Bar&) override {
        if (bar_index_ == 0) strategy_entry(first_, true, na, 110.0, 1.0);
        if (bar_index_ == 1) {
            before_second.capture(*this);
            strategy_entry(second_, true, na, 110.0, 3.0);
            check_pending(*this, before_second, first_, second_, na, 110.0);
        }
        if (bar_index_ == 3) strategy_close_all();
    }

private:
    std::string first_, second_;
};

void run_lookup_case(const std::string& first, const std::string& second, int expected_trades) {
    SourceKeyLookupProbe probe(first, second);
    std::vector<Bar> bars{
        {100.0, 100.0, 100.0, 100.0, 1.0, 1700000040000LL},
        {100.0, 100.0, 100.0, 100.0, 1.0, 1700000100000LL},
        {100.0, 110.0, 100.0, 110.0, 1.0, 1700000160000LL},
        {110.0, 110.0, 110.0, 110.0, 1.0, 1700000220000LL},
        {110.0, 110.0, 110.0, 110.0, 1.0, 1700000280000LL},
    };
    probe.run(bars.data(), static_cast<int>(bars.size()));
    check_completed(probe, expected_trades);
    if (probe.trade_count() != expected_trades) {
        std::fprintf(stderr, "NOT COMPARED %s/%s: got %d stop trades, expected %d\n",
                     first.c_str(), second.c_str(), probe.trade_count(), expected_trades);
        return;
    }
    if (expected_trades) {
        const auto trade = probe.get_trade(0);
        CHECK(trade.entry_id == first);
        CHECK(trade.entry_bar_index == 2);
        CHECK(trade.exit_bar_index == 4);
        CHECK(trade.entry_price == 110.0);
        CHECK(trade.exit_price == 110.0);
        CHECK(trade.qty == 1.0);
        CHECK(trade.pnl == 0.0);
    }
}
} // namespace

int main() {
    const std::string prefix(512, 'Q');
#ifdef PINEFORGE_TEST_NARROW_SOURCE_KEY
    const bool short_match = narrow_source_keys_match("A", "E");
    const bool long_match = narrow_source_keys_match(prefix + "A", prefix + "E");
    const bool control_match = narrow_source_keys_match("A", "B");
    if (!short_match || !long_match || control_match) {
        std::fprintf(stderr, "NOT COMPARED: narrow key matches short=%d long=%d control=%d; "
                             "expected 1, 1, 0\n", short_match, long_match, control_match);
        return 1;
    }
#endif
    // Derived from rule 5, not measured
    // expectation corrected: refusal -> two trades, because only a matching
    // full id replaces the first limit, even when the hashes match.
    for (const bool use_order : {false, true}) {
        run_case("A", "E", use_order, 2);
        run_case("E", "A", use_order, 2);
        run_case("A", "A", use_order, 1);
        run_case("A", "B", use_order, 2);
        run_case(prefix + "A", prefix + "E", use_order, 2);
    }
    // Derived from rule 19, not measured
    // expectation corrected: refusal -> one trade, because the second stop
    // needs 150 against 100 equity. With no units it cancels only its own id.
    run_lookup_case("A", "E", 1);
    run_lookup_case("E", "A", 1);
    run_lookup_case("A", "A", 0);
    run_lookup_case("A", "B", 1);
    return failures == 0 ? 0 : 1;
}
