// Public pending-order, native-event and trade observations.
//
// The first X turns the projected book short. A full close has no long
// units left to claim and leaves X in place. The second X is sized with
// the first still counted, then replaces it, whether staged or live.
//
// When the close comes first, it and X work independently. Match the
// surviving queue places to fills and lots by id and comment.
//
// Recorded on TradingView, pyramiding 1, a long held: a market order that
// turns it, then a limit of the same id. No order is left and the long stays.
// The same with a stop in the limit's place and a close_all called last: the
// close sends nothing either. The limit followed by close_all is derived.
#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <variant>
#include <vector>

using namespace pineforge;

namespace {

int failures = 0;
const char* row_name = "";

#define CHECK(condition) do {                                                  \
    if (!(condition)) {                                                        \
        std::fprintf(stderr, "FAIL %s:%d [%s] %s\n", __FILE__, __LINE__,         \
                     row_name, #condition);                                    \
        ++failures;                                                            \
    }                                                                          \
} while (0)

constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1'736'121'600'000LL;
constexpr double seed_units = 1.0;
constexpr double reissue_units = 2.0;

enum class Close { None, Named, Empty, All };

bool full_close(Close close) {
    return close == Close::Empty || close == Close::All;
}

const char* close_label(Close close) {
    return close == Close::Empty ? "__pine_close_all" : "__close__";
}

struct Row {
    const char* name;
    Close close;
    int pyramiding;
};

constexpr Row rows[] = {
    {"probe-close", Close::Named, 1},
    {"probe-close-all", Close::All, 1},
    {"control-close", Close::None, 1},
    {"control-close-all", Close::None, 1},
    {"site-close-empty", Close::Empty, 3},
    {"site-close-all", Close::All, 3},
    {"site-control", Close::None, 3},
};

std::vector<pf_pending_order_v1_t> pending_x(source::PineStrategyHost& host) {
    std::vector<pf_pending_order_v1_t> result;
    const int count = strategy_pending_orders_len(&host);
    CHECK(count >= 0);
    for (int i = 0; i < count; ++i) {
        pf_pending_order_v1_t row{};
        const int status = strategy_pending_order_get(&host, i, &row, sizeof row);
        CHECK(status == 0);
        if (status == 0 && std::strcmp(row.id, "X") == 0) result.push_back(row);
    }
    return result;
}

class QueueHost : public source::PineStrategyHost {
public:
    std::uint64_t place(const char* id) const {
        std::uint64_t result = 0;
        link_.standing_orders([&](const auto& order) {
            if (order.id == id) {
                CHECK(result == 0);
                result = order.place;
            }
            return true;
        });
        return result;
    }

    bool default_sized(const char* id) const {
        bool result = false;
        for (const auto& row : source_pending_view())
            if (row.id == id) result = std::isnan(row.qty);
        return result;
    }
};

class ReissueHost final : public QueueHost {
public:
    using BacktestEngine::open_trade_entry_id;
    using BacktestEngine::open_trade_entry_price;
    using BacktestEngine::open_trade_size;

    explicit ReissueHost(const Row& row) : row_(row) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 100'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = seed_units;
        config.pyramiding = row.pyramiding;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1.0);
        fixture_retain_all_events();
    }

    bool seed_ready = false;
    int sequence_calls = 0;
    std::uint64_t reissued = 0;

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("L", true);
        if (pine_bar_index() != 1) return;
        ++sequence_calls;
        seed_ready = physical_position().signed_units == seed_units
            && physical_position().lot_count == 1
            && open_trade_entry_id(0) == "L";
        strategy_entry("X", false);
        const auto first_place = place("X");
        CHECK(first_place != 0);
        const auto first = pending_x(*this);
        CHECK(first.size() == 1);
        CHECK(default_sized("X"));
        switch (row_.close) {
        case Close::None: break;
        case Close::Named: strategy_close("L"); break;
        case Close::Empty: strategy_close(""); break;
        case Close::All: strategy_close_all(); break;
        }
        if (full_close(row_.close)) {
            // The full close neither places an order nor withdraws X.
            CHECK(pending_order_count() == 1);
            CHECK(place("X") == first_place);
            CHECK(default_sized("X"));
        }
        strategy_entry("X", false, missing, missing, reissue_units);
        reissued = place("X");
        CHECK(reissued != 0);
    }

private:
    Row row_;
};

void check_row(const Row& row) {
    row_name = row.name;
    ReissueHost host(row);
    const Bar warmup[] = {
        {100, 100, 100, 100, 1, start},
        {100, 100, 100, 100, 1, start + 60'000},
    };
    const bool began = host.stream_begin(warmup, 2, "1", "1");
    CHECK(began);
    CHECK(host.last_error().empty());
    if (!began) return;
    CHECK(host.sequence_calls == 1);
    CHECK(host.seed_ready);
    CHECK(host.physical_position().signed_units == seed_units);

    // stream_begin has flushed the final historical callback but has not
    // consumed the following open. Inspect actual pending instructions here.
    const auto pending = pending_x(host);
    CHECK(pending.size() == 1);
    if (pending.size() == 1) {
        CHECK(pending[0].qty == reissue_units);
        CHECK(pending[0].is_long == 0);
        CHECK(host.place("X") == host.reissued);
    }
    if (full_close(row.close)) CHECK(strategy_pending_orders_len(&host) == 1);

    // The stream avoids end-of-range liquidation/report artifacts. The first
    // tick is exactly the next bar's open, at the same price as the callback.
    CHECK(host.stream_push_tick(TradeTick{start + 120'000, 1, 100.0, 1.0}));
    CHECK(host.last_error().empty());
    int x_fills = 0;
    double x_opened = 0.0;
    double x_closed = 0.0;
    int parent_fills = 0;
    for (const auto& event : host.native_events(0)) {
        if (!event.command) continue;
        const auto* fill = std::get_if<native_order::ExecutionAppliedEvent>(&*event.command);
        if (fill && fill->request().label == close_label(row.close)) ++parent_fills;
        if (!fill || fill->request().label != "X") continue;
        CHECK(fill->handle().incarnation == host.reissued);
        ++x_fills;
        x_opened += fill->opened_units;
        x_closed += fill->closed_units;
    }
    // Derived, not measured: TradingView read on 2026-12-12 that a close called after a turn never fills, and that a second market call of
    // one id replaces the first with its own size. The two together were not captured.
    // expectation corrected: 0 -> 1 closed and -2 -> -1 opened, because
    // the full close placed nothing and X trades against the long.
    const double expected_x_closed = seed_units;
    const double expected_short = reissue_units - expected_x_closed;
    std::fprintf(stderr, "[%s] close fills=%d, X fills=%d, closed=%.17g, opened=%.17g, position=%.17g, lots=%zu\n",
                 row_name, parent_fills, x_fills, x_closed, x_opened, host.physical_position().signed_units,
                 host.physical_position().lot_count);
    CHECK(host.place("X") == 0);
    CHECK(parent_fills == 0);
    CHECK(x_fills == 1);
    CHECK(x_opened == -expected_short);
    CHECK(x_closed == expected_x_closed);
    CHECK(host.physical_position().signed_units == -expected_short);
    CHECK(host.physical_position().lot_count == 1);
    CHECK(host.open_trade_entry_id(0) == "X");
    CHECK(host.open_trade_size(0) == -expected_short);
    CHECK(host.open_trade_entry_price(0) == 100.0);
    CHECK(host.trade_count() == 1);
    if (host.trade_count() == 1) {
        const auto& trade = host.get_trade(0);
        CHECK(trade.entry_id == "L");
        CHECK(trade.qty == seed_units);
        CHECK(trade.entry_price == 100.0);
        CHECK(trade.exit_price == 100.0);
        CHECK(trade.exit_id == "X");
        CHECK(trade.entry_time == start + 60'000);
        CHECK(trade.exit_time == start + 120'000);
    }
    CHECK(strategy_pending_orders_len(&host) == 0);
}

enum class ScopeCase {
    DifferentId, QueuedReplacement, ReversalCloseAllCapture,
    IncarnationSupersededDefinition, IncarnationDifferentId
};

struct ScopeRow {
    const char* name;
    ScopeCase scenario;
};

constexpr ScopeRow scope_rows[] = {
    {"lookup-different-id", ScopeCase::DifferentId},
    {"lookup-queued-replacement", ScopeCase::QueuedReplacement},
    {"reversal-close-all-capture", ScopeCase::ReversalCloseAllCapture},
    {"incarnation-superseded-definition", ScopeCase::IncarnationSupersededDefinition},
    {"incarnation-different-id", ScopeCase::IncarnationDifferentId},
};

constexpr char queued_definition_comment[] = "queued definition";
constexpr char reissued_definition_comment[] = "reissued definition";

bool incarnation_case(ScopeCase scenario) {
    return scenario == ScopeCase::IncarnationSupersededDefinition
        || scenario == ScopeCase::IncarnationDifferentId;
}

std::vector<pf_pending_order_v1_t> pending_rows(source::PineStrategyHost& host) {
    std::vector<pf_pending_order_v1_t> result;
    const int count = strategy_pending_orders_len(&host);
    CHECK(count >= 0);
    for (int index = 0; index < count; ++index) {
        pf_pending_order_v1_t row{};
        const int status = strategy_pending_order_get(&host, index, &row, sizeof row);
        CHECK(status == 0);
        if (status == 0) result.push_back(row);
    }
    return result;
}

int pending_id_count(const std::vector<pf_pending_order_v1_t>& rows, const char* id) {
    int count = 0;
    for (const auto& row : rows)
        if (std::strcmp(row.id, id) == 0) ++count;
    return count;
}

const pf_pending_order_v1_t* pending_id(
        const std::vector<pf_pending_order_v1_t>& rows, const char* id) {
    for (const auto& row : rows)
        if (std::strcmp(row.id, id) == 0) return &row;
    return nullptr;
}

class ScopeProbeHost final : public QueueHost {
public:
    using BacktestEngine::open_trade_entry_id;
    using BacktestEngine::open_trade_size;

    explicit ScopeProbeHost(ScopeCase scenario) : scenario_(scenario) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 100'000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = seed_units;
        config.pyramiding = 3;
        config.margin_long = 100.0;
        config.margin_short = 100.0;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.0;
        config.slippage = 0;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        if (scenario == ScopeCase::ReversalCloseAllCapture) {
            config.initial_capital = 1'000'000.0;
            config.pyramiding = 1;
            // Margins stay at 100/100. The commission keeps the market S live
            // instead of taking the zero-cost batch of the same bar.
            config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
            config.commission_value = 0.25;
        }
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1.0);
        if (scenario == ScopeCase::ReversalCloseAllCapture) set_syminfo_mintick(0.25);
        fixture_retain_all_events();
    }

    int capture_sequence_calls = 0;
    int capture_release_checks = 0;
    int incarnation_sequence_calls = 0;
    int incarnation_reissue_calls = 0;
    int incarnation_next_calls = 0;
    std::uint64_t close_place = 0, first_place = 0, second_place = 0;

    void stage_reversal_close_all_capture();
    void check_reversal_close_all_release();
    void stage_incarnation_sequence();

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_entry("L", true);
            return;
        }
        if (pine_bar_index() == 1) {
            switch (scenario_) {
            case ScopeCase::DifferentId:
                strategy_entry("X", false);
                strategy_close_all();
                strategy_entry("Y", false);
                break;
            case ScopeCase::QueuedReplacement:
                strategy_close_all();
                strategy_entry("X", false);
                strategy_entry("X", false, missing, missing, reissue_units);
                break;
            case ScopeCase::ReversalCloseAllCapture:
                stage_reversal_close_all_capture();
                break;
            case ScopeCase::IncarnationSupersededDefinition:
            case ScopeCase::IncarnationDifferentId:
                stage_incarnation_sequence();
                break;
            }
            return;
        }
        if (pine_bar_index() == 2 && scenario_ == ScopeCase::ReversalCloseAllCapture)
            check_reversal_close_all_release();
        if (pine_bar_index() == 2 && incarnation_case(scenario_)) {
            ++incarnation_next_calls;
            strategy_entry("Z", false, missing, missing, seed_units);
        }
    }

private:
    ScopeCase scenario_;
};

int open_id_count(const ScopeProbeHost& host, const char* id) {
    int count = 0;
    for (std::size_t index = 0; index < host.physical_position().lot_count; ++index) {
        if (host.open_trade_entry_id(static_cast<int>(index)) == id) ++count;
    }
    return count;
}

// Signed units for the matching live lots, as in physical_position().
double open_id_signed_units(const ScopeProbeHost& host, const char* id) {
    double units = 0.0;
    for (std::size_t index = 0; index < host.physical_position().lot_count; ++index) {
        if (host.open_trade_entry_id(static_cast<int>(index)) == id)
            units += host.open_trade_size(static_cast<int>(index));
    }
    return units;
}

int fill_id_count(const ScopeProbeHost& host, const char* id) {
    int count = 0;
    for (const auto& event : host.native_events(0)) {
        if (!event.command) continue;
        const auto* fill = std::get_if<native_order::ExecutionAppliedEvent>(&*event.command);
        if (fill && fill->request().label == id) ++count;
    }
    return count;
}

void ScopeProbeHost::stage_incarnation_sequence() {
    ++incarnation_sequence_calls;
    CHECK(fill_id_count(*this, "L") == 1);
    const auto seed = native_open_lots(missing);
    CHECK(seed.size() == 1);
    if (seed.size() == 1) {
        CHECK(seed[0].entry_label == "L");
        CHECK(seed[0].signed_units == seed_units);
        CHECK(seed[0].entry_incarnation != 0);
    }

    strategy_close_all();
    CHECK(pending_order_count() == 1);
    close_place = place("");
    CHECK(close_place != 0);
    if (!seed.empty()) CHECK(close_place > seed.front().entry_incarnation);
    strategy_entry("X", false, missing, missing, missing, queued_definition_comment);

    first_place = place("X");
    CHECK(first_place > close_place);
    const auto live = pending_rows(*this);
    CHECK(pending_id_count(live, "__close__") == 1);
    const auto* close_row = pending_id(live, "__close__");
    CHECK(close_row != nullptr);
    CHECK(place("") == close_place);
    CHECK(pending_id_count(live, "X") == 1);
    const auto* x = pending_id(live, "X");
    CHECK(x != nullptr);
    if (x) {
        CHECK(std::strcmp(x->comment, queued_definition_comment) == 0);
        CHECK(default_sized("X"));
        CHECK(std::isnan(x->limit_price));
        CHECK(std::isnan(x->stop_price));
        CHECK(x->is_long == 0);
    }
    CHECK(fill_id_count(*this, "__close__") == 0);
    CHECK(fill_id_count(*this, "X") == 0);
    CHECK(physical_position().signed_units == seed_units);

    const char* reissued_id = scenario_ == ScopeCase::IncarnationSupersededDefinition ? "X" : "Y";
    strategy_entry(reissued_id, false, missing, missing, reissue_units, reissued_definition_comment);
    ++incarnation_reissue_calls;
    second_place = place(reissued_id);
    CHECK(second_place > first_place);
}

void ScopeProbeHost::stage_reversal_close_all_capture() {
    ++capture_sequence_calls;
    CHECK(physical_position().signed_units == seed_units);
    CHECK(physical_position().lot_count == 1);
    CHECK(open_id_count(*this, "L") == 1);
    CHECK(open_id_signed_units(*this, "L") == seed_units);
    CHECK(fill_id_count(*this, "S") == 0);

    // The market order counts as an open short until the calculation ends,
    // so the limit finds no free place. It is refused, and the older order
    // of its id ends with it.
    strategy_entry("S", false);
    const auto market = pending_rows(*this);
    CHECK(pending_id_count(market, "S") == 1);
    const auto* live_s = pending_id(market, "S");
    CHECK(live_s != nullptr);
    if (live_s) {
        CHECK(place("S") != 0);
        CHECK(default_sized("S"));
        CHECK(std::isnan(live_s->limit_price));
        CHECK(std::isnan(live_s->stop_price));
        CHECK(live_s->is_long == 0);
    }

    strategy_entry("S", false, 101.75, missing, missing, {}, "g1", 2);
    const auto before_close = pending_rows(*this);
    CHECK(pending_id_count(before_close, "S") == 0);

    // For the calculation the long is already gone. A full close finds
    // nothing of it to close.
    strategy_close_all();
    const auto staged = pending_rows(*this);
    CHECK(pending_id_count(staged, "__close__") == 0);
    CHECK(pending_id_count(staged, "S") == 0);
    CHECK(place("S") == 0);
    CHECK(fill_id_count(*this, "__close__") == 0);
    CHECK(fill_id_count(*this, "S") == 0);
    CHECK(physical_position().signed_units == seed_units);
}

void ScopeProbeHost::check_reversal_close_all_release() {
    ++capture_release_checks;
    // Historical matching has already processed this bar's open. Observe
    // here, before range-end finalization; issue no next-bar replacement.
    const int s_fills = fill_id_count(*this, "S");
    const int s_lots = open_id_count(*this, "S");
    std::fprintf(stderr, "[%s] released S fills=%d, open S=%d, position=%.17g, lots=%zu\n",
                 row_name, s_fills, s_lots, physical_position().signed_units,
                 physical_position().lot_count);
    // Nothing was sent, so nothing fills and the long stays.
    CHECK(s_fills == 0);
    CHECK(s_lots == 0);
    CHECK(physical_position().lot_count == 1);
    CHECK(physical_position().signed_units == seed_units);
    CHECK(open_id_signed_units(*this, "L") == seed_units);
    CHECK(fill_id_count(*this, "__close__") == 0);
    CHECK(trade_count() == 0);
    CHECK(pending_id_count(pending_rows(*this), "S") == 0);
    CHECK(strategy_pending_orders_len(this) == 0);
}

void check_incarnation_row(ScopeProbeHost& host, bool same_id) {
    const char* reissued_id = same_id ? "X" : "Y";
    CHECK(host.incarnation_sequence_calls == 1);
    CHECK(host.incarnation_reissue_calls == 1);
    CHECK(host.incarnation_next_calls == 0);
    CHECK(host.place("") == host.close_place);
    const auto live = pending_rows(host);
    CHECK(pending_id_count(live, "__close__") == 1);
    CHECK(pending_id_count(live, "X") == 1);
    CHECK(pending_id_count(live, "Y") == (same_id ? 0 : 1));
    // Only the second X survives a replacement. Y leaves the first X live.
    CHECK(host.place(reissued_id) == host.second_place);
    const auto* reissued = pending_id(live, reissued_id);
    CHECK(reissued != nullptr);
    if (reissued) {
        CHECK(std::strcmp(reissued->comment, reissued_definition_comment) == 0);
        CHECK(reissued->qty == reissue_units);
    }
    if (!same_id) {
        const auto* x = pending_id(live, "X");
        CHECK(x != nullptr && std::strcmp(x->comment, queued_definition_comment) == 0);
        CHECK(host.place("X") == host.first_place);
    }

    CHECK(host.stream_push_tick(TradeTick{start + 120'000, 1, 100.0, 1.0}));
    CHECK(host.last_error().empty());
    // Derived from the rule; no TradingView recording.
    // The close fills first and does not submit another entry.
    std::uint64_t close_ordinal = 0;
    for (const auto& event : host.native_events(0)) {
        if (!event.command) continue;
        const auto* fill = std::get_if<native_order::ExecutionAppliedEvent>(&*event.command);
        if (!fill) continue;
        if (fill->handle().incarnation == host.close_place) {
            close_ordinal = event.ordinal;
            CHECK(fill->closed_units == seed_units);
            CHECK(fill->opened_units == 0.0);
        } else if (fill->request().label == "X" || fill->request().label == "Y") {
            CHECK(close_ordinal != 0 && event.ordinal > close_ordinal);
            CHECK(fill->handle().incarnation ==
                  (fill->request().label == reissued_id ? host.second_place : host.first_place));
        }
    }
    CHECK(close_ordinal != 0);
    CHECK(fill_id_count(host, "__close__") == 1);
    CHECK(fill_id_count(host, "X") == 1);
    CHECK(fill_id_count(host, "Y") == (same_id ? 0 : 1));
    const auto opened = host.native_open_lots(missing);
    CHECK(opened.size() == (same_id ? 1u : 2u));
    CHECK(host.physical_position().signed_units == -reissue_units - (same_id ? 0.0 : seed_units));
    for (const bool first : {true, false}) {
        const auto expected = first ? host.first_place : host.second_place;
        const auto id = first ? "X" : reissued_id;
        const auto comment = first ? queued_definition_comment : reissued_definition_comment;
        int matching_lots = 0;
        for (const auto& lot : opened) {
            if (lot.entry_label != id || lot.entry_comment != comment) continue;
            ++matching_lots;
            CHECK(lot.entry_incarnation == expected);
            const double units = lot.entry_comment == reissued_definition_comment
                ? reissue_units : seed_units;
            CHECK(lot.signed_units == -units);
        }
        CHECK(matching_lots == (same_id && first ? 0 : 1));
    }
    CHECK(strategy_pending_orders_len(&host) == 0);

    // The next entry takes a later place than either call.
    CHECK(host.stream_advance_time(start + 180'000));
    CHECK(host.last_error().empty());
    CHECK(host.incarnation_next_calls == 1);
    const auto expected_next = host.place("Z");
    CHECK(expected_next > host.second_place);
    const auto pending_next = pending_rows(host);
    CHECK(pending_id_count(pending_next, "Z") == 1);
    const auto* z = pending_id(pending_next, "Z");
    CHECK(z != nullptr);
    if (z) CHECK(z->qty == seed_units);
    CHECK(host.stream_push_tick(TradeTick{start + 180'000, 2, 100.0, 1.0}));
    CHECK(host.last_error().empty());
    CHECK(fill_id_count(host, "Z") == 1);
    int next_lots = 0;
    for (const auto& lot : host.native_open_lots(missing)) {
        if (lot.entry_label != "Z") continue;
        ++next_lots;
        CHECK(lot.entry_incarnation == expected_next);
        CHECK(lot.signed_units == -seed_units);
    }
    CHECK(next_lots == 1);
    CHECK(strategy_pending_orders_len(&host) == 0);
}

void check_scope_row(const ScopeRow& row) {
    row_name = row.name;
    ScopeProbeHost host(row.scenario);
    if (row.scenario == ScopeCase::ReversalCloseAllCapture) {
        // The host's historical run supports the seed's magnifier mode.
        // These inputs would make a sell limit executable at the next open.
        const Bar tape[] = {
            {100.25, 100.25, 100.25, 100.25, 1, start},
            {101.5, 103.0, 101.5, 102.25, 1, start + 60'000},
            {102.25, 102.25, 102.0, 102.0, 1, start + 120'000},
        };
        host.run(tape, 3, "", "", true, 4, MagnifierDistribution::ENDPOINTS);
        CHECK(host.last_error().empty());
        CHECK(host.capture_sequence_calls == 1);
        CHECK(host.capture_release_checks == 1);
        return;
    }
    const Bar warmup[] = {
        {100, 100, 100, 100, 1, start},
        {100, 100, 100, 100, 1, start + 60'000},
    };
    const bool began = host.stream_begin(warmup, 2, "1", "1");
    CHECK(began);
    CHECK(host.last_error().empty());
    if (!began) return;

    if (incarnation_case(row.scenario)) {
        check_incarnation_row(host, row.scenario == ScopeCase::IncarnationSupersededDefinition);
        return;
    }
    const auto staged = pending_rows(host);
    if (row.scenario == ScopeCase::DifferentId) {
        // X turns the book short. The close has no long units to take
        // and Y has a different id, so X and Y both stand.
        CHECK(pending_id_count(staged, "X") == 1);
        CHECK(pending_id_count(staged, "Y") == 1);
        const auto* x = pending_id(staged, "X");
        const auto* y = pending_id(staged, "Y");
        CHECK(x != nullptr && host.default_sized("X"));
        CHECK(y != nullptr && host.default_sized("Y"));
        CHECK(host.stream_push_tick(TradeTick{start + 120'000, 1, 100.0, 1.0}));
        CHECK(host.last_error().empty());
        CHECK(host.physical_position().signed_units == -2.0);
        CHECK(host.physical_position().lot_count == 2);
        CHECK(open_id_count(host, "X") == 1);
        CHECK(open_id_count(host, "Y") == 1);
        CHECK(open_id_signed_units(host, "X") == -seed_units);
        CHECK(open_id_signed_units(host, "Y") == -seed_units);
        CHECK(fill_id_count(host, "X") == 1);
        CHECK(fill_id_count(host, "Y") == 1);
    } else if (row.scenario == ScopeCase::QueuedReplacement) {
        // The close has its own order. The second X replaces the first
        // and opens two units after the close fills.
        CHECK(pending_id_count(staged, "X") == 1);
        const auto* x = pending_id(staged, "X");
        CHECK(x != nullptr);
        if (x) CHECK(x->qty == reissue_units);
        CHECK(host.stream_push_tick(TradeTick{start + 120'000, 1, 100.0, 1.0}));
        CHECK(host.last_error().empty());
        CHECK(host.physical_position().signed_units == -reissue_units);
        CHECK(host.physical_position().lot_count == 1);
        CHECK(open_id_count(host, "X") == 1);
        CHECK(open_id_signed_units(host, "X") == -reissue_units);
        CHECK(fill_id_count(host, "X") == 1);
    }
    CHECK(strategy_pending_orders_len(&host) == 0);
}

} // namespace

int main(int argc, char** argv) {
    if (argc > 2) return 2;
    bool matched = false;
    for (const auto& row : rows) {
        if (argc == 2 && std::strcmp(argv[1], row.name) != 0) continue;
        matched = true;
        const int before = failures;
        check_row(row);
        std::fprintf(stderr, "[%s] %s (%d failed checks)\n",
                     row.name, failures == before ? "PASS" : "FAIL", failures - before);
    }
    for (const auto& row : scope_rows) {
        if (argc == 2 && std::strcmp(argv[1], row.name) != 0) continue;
        matched = true;
        const int before = failures;
        check_scope_row(row);
        std::fprintf(stderr, "[%s] %s (%d failed checks)\n",
                     row.name, failures == before ? "PASS" : "FAIL", failures - before);
    }
    if (!matched) {
        std::fprintf(stderr, "unknown pending-order row\n");
        return 2;
    }
    return failures == 0 ? 0 : 1;
}
