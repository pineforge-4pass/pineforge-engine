#include "native_match_book_fixture.hpp"

#include <pineforge/native_c_api.h>
#include <pineforge/native_host.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
namespace no = pineforge::native_order;

int checks = 0;
int failures = 0;
#define CHECK(expr) do {                                                     \
    ++checks;                                                               \
    if (!(expr)) {                                                          \
        ++failures;                                                         \
        std::fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #expr); \
    }                                                                       \
} while (false)

bool comparable(const char* what, int actual, int expected) {
    ++checks;
    if (actual == expected && expected > 0) return true;
    ++failures;
    std::fprintf(stderr, "NOT COMPARED %s: missing or unequal counts %d and %d\n",
                 what, actual, expected);
    return false;
}

constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t time_at(int i) { return 1736121600000LL + 60000LL * i; }

std::vector<Bar> minutes(int count) {
    std::vector<Bar> bars;
    for (int i = 0; i < count; ++i)
        bars.push_back({100, 101, 99, 100, 1, time_at(i)});
    return bars;
}

source::PineStrategyConfig settings(int lots, bool on_close, bool any) {
    source::PineStrategyConfig config;
    config.initial_capital = 1000000;
    config.default_qty_type = static_cast<int>(QtyType::FIXED);
    config.default_qty_value = 1;
    config.pyramiding = lots;
    config.process_orders_on_close = on_close;
    config.close_entries_rule_any = any;
    config.commission_value = 0;
    config.margin_long = config.margin_short = 100;
    return config;
}

class Probe : public source::PineStrategyHost {
public:
    using Script = std::function<void(Probe&, int, const Bar&)>;
    Probe(const source::PineStrategyConfig& config, Script script, double tick = 0.25)
        : script_(std::move(script)) {
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(tick);
    }

    void on_source_bar(const Bar& bar) override { script_(*this, pine_bar_index(), bar); }
    void on_native_applied_event(const no::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        if (event.opened_units > 0) ++buys;
        if (event.closed_units > 0) ++sales;
    }
    void play(const std::vector<Bar>& bars) {
        run(bars.data(), static_cast<int>(bars.size()), "1", "1");
        CHECK(last_error().empty());
    }

    int buys = 0;
    int sales = 0;
private:
    Script script_;
};

// Rules 4 and 16: every distinct name adds one lot at the following open.
void test_distinct_entries() {
    for (int n : {128, 256, 65}) {
        Probe host(settings(100000, false, true), [n](Probe& p, int i, const Bar&) {
            if (i < n) p.strategy_entry("root-" + std::to_string(i), true);
        });
        host.set_realtime_tail(true, n + 1);
        host.fixture_retain_all_events();
        host.play(minutes(n + 1));
        CHECK(host.buys == n);
        CHECK(host.sales == 0);
        CHECK(host.trade_count() == 0);
        CHECK(host.physical_position().lot_count == static_cast<std::size_t>(n));
    }
}

void padding(Probe& p, int count) {
    for (int i = 0; i < count; ++i)
        p.strategy_order("padding-" + std::to_string(i), true, 1, 25);
}

void legs(Probe& p, const std::string& parent, int base, bool cancel = false,
          int first_kind = 0) {
    for (int kind = first_kind; kind < 3; ++kind) {
        for (int i = 0; i < base + kind; ++i) {
            const auto id = parent + "-leg-" + std::to_string(kind) + "-" + std::to_string(i);
            if (cancel) p.strategy_exit_cancel_bracket(id, parent);
            else p.strategy_exit(id, parent, kind == 0 ? 250 : na, kind == 1 ? 50 : na,
                                 na, kind == 2 ? 4 : na, kind == 2 ? 300 : na, 100, {}, 1, id);
        }
    }
}

void test_repeated_names() {
    for (int b : {2, 3}) {
        std::vector<std::string> entries;
        for (int j = 0; j < b; ++j)
            entries.insert(entries.end(), 16 + b + j, "cohort-" + std::to_string(j));
        const int total = b * (16 + b) + b * (b - 1) / 2;
        std::vector<double> held;
        Probe host(settings(b * (16 + 2 * b), true, false), [&](Probe& p, int i, const Bar&) {
            if (i < total) p.strategy_entry(entries[i], true);
            if (i == total || i == total + 5) held.push_back(p.live_position_size());
            if (i == total) p.strategy_close_all();
        });
        host.play(minutes(total + 7));
        CHECK(held == std::vector<double>({static_cast<double>(total), 0}));
    }
}

void test_waiting_entry() {
    for (int b : {2, 3}) {
        std::vector<double> held;
        Probe host(settings(1, false, false), [&](Probe& p, int i, const Bar&) {
            if (i == 0) padding(p, 17 + b);
            if (i == 1) {
                p.strategy_entry("waiting-parent", true, na, na, 100);
                legs(p, "waiting-parent", b);
            }
            if (i == 2 || i == 7 || i == 10) held.push_back(p.live_position_size());
            if (i == 2) {
                legs(p, "waiting-parent", b, true, 2);
                p.strategy_close_all();
            }
            if (i == 8) p.strategy_entry("binding-next-parent", true, na, na, 100);
        });
        host.play(minutes(11));
        CHECK(held == std::vector<double>({100, 0, 100}));
    }
}

void test_alternating_names() {
    const auto name = [](int i) { return "bound-parent-" + std::to_string(i); };
    for (int b : {2, 3}) {
        const int n = b + 1;
        std::vector<double> held;
        Probe host(settings(n + 1, true, true), [&](Probe& p, int i, const Bar&) {
            if (i == 0) padding(p, 17 + n + b);
            if (i > 0 && i <= n) p.strategy_entry(name(i - 1), true, na, na, 100);
            if (i == n + 1 || i == n + 7 || i == n + 9 || i == n + 11)
                held.push_back(p.live_position_size());
            if (i == n + 1) {
                for (int j = 0; j < n; ++j) legs(p, name(j), b);
                for (int j = 0; j < n; j += 2) {
                    legs(p, name(j), b, true);
                    p.strategy_close(name(j), {}, 100);
                }
            }
            if (i == n + 8) p.strategy_close_all();
            if (i == n + 10) p.strategy_entry("legs-next-cycle-parent", true, na, na, 100);
        });
        host.play(minutes(n + 12));
        CHECK(held == std::vector<double>({100.0 * n, 100.0 * (n / 2), 0, 100}));
    }
}

enum class Change { RemoveBoth, RemoveStop, MoveStop, MoveLimit, Cancel };

void test_changing_exits() {
    for (int length : {16, 32}) {
        const int end = 2 + length;
        std::vector<double> expected(length + 1, 100);
        expected.insert(expected.end(), {0, 0, 100});
        for (double qty : {1.0, na}) {
            for (auto change : {Change::RemoveBoth, Change::RemoveStop, Change::MoveStop,
                                Change::MoveLimit, Change::Cancel}) {
                std::vector<double> held;
                Probe host(settings(2, true, true), [&](Probe& p, int i, const Bar&) {
                    if (i == 0) padding(p, 17);
                    if (i == 1) p.strategy_entry("retention-parent", true, na, na, 100);
                    if (i >= 2) held.push_back(p.live_position_size());
                    if (i == end) p.strategy_close_all();
                    if (i == end + 2)
                        p.strategy_entry("retention-next-parent", true, na, na, 100);
                    if (i < 2 || i >= end) return;
                    const int j = i - 2;
                    const bool even = j % 2 == 0;
                    if (change == Change::Cancel && !even) {
                        p.strategy_cancel("retention-exit");
                        return;
                    }
                    double limit = 250;
                    double stop = na;
                    if (change == Change::RemoveBoth && !even) limit = na;
                    if (change == Change::RemoveStop && even) stop = 50;
                    if (change == Change::MoveStop && even) stop = 50 - 0.25 * j;
                    if (change == Change::MoveLimit) limit += j;
                    p.strategy_exit("retention-exit", "retention-parent", limit, stop,
                                    na, na, na, 100, {}, qty, "retention-exit");
                });
                host.play(minutes(end + 4));
                CHECK(held == expected);
            }
        }
    }
}

// Rules 4 and 9: only the first pair can acquire a lot.
void test_one_reached_bracket() {
    for (int n : {128, 256}) {
        auto bars = minutes(n + 2);
        for (auto& bar : bars) {
            bar.volume = 1000;
            bar.low = 99.5;
        }
        bars[n].low = 98;
        bars[n].close = 98.5;
        auto config = settings(1, false, false);
        config.initial_capital = 10000;
        config.default_qty_value = 0.01;
        Probe host(config, [n](Probe& p, int i, const Bar& bar) {
            if (i >= n) return;
            const auto id = "E" + std::to_string(i);
            p.strategy_entry(id, true);
            p.strategy_exit("X" + std::to_string(i), id, na, bar.close * 0.99);
        });
        host.set_broker_state_hash_recording(true);
        host.play(bars);
        CHECK(host.buys == 1);
        CHECK(host.sales == 1);
        if (!comparable("bracket trades", host.trade_count(), 1)) continue;
        const auto& trade = host.get_trade(0);
        CHECK(trade.qty == 0.01);
        CHECK(trade.entry_id == "E0" && trade.exit_id == "X0");
        CHECK(trade.exit_price == 99);
        CHECK(trade.entry_time == time_at(1) && trade.entry_bar_index == 1);
        CHECK(trade.exit_time == time_at(n) && trade.exit_bar_index == n);
        CHECK(trade.exit_from_bracket && !trade.open_at_end);
    }
}

// Rules 5, 15 and 16. Use current executions to observe each fill separately
// while the callback still holds the groups and their opening handles.
class Groups final : public NativeStrategyHost {
public:
    using Order = no::RequestHandle;
    using Group = no::CohortHandle;
    using Units = std::pair<double, double>;

    void play(std::function<void()> orders) {
        orders_ = std::move(orders);
        NativeRunSpec spec;
        spec.identity = {"groups", 1};
        spec.tickerid = "1";
        spec.input_tf = spec.script_tf = "1";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = 1000000;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = 0.25;
        spec.max_open_lots = 100000;
        CHECK(configure_native(spec).status == NativeSetupStatus::Applied);
        const auto bars = minutes(1);
        run(bars.data(), 1, "1", "1");
        CHECK(last_error().empty());
    }

    void on_native_bar(const Bar&, const NativeDecisionContext&) override { orders_(); }

    Order bid(const char* label, Group group) {
        no::Request request{no::Transact{1}, label, ""};
        request.trigger = no::Limit{50};
        auto order = submit(request).handle.value();
        cohort_add(group, order);
        return order;
    }

    Order buy(const char* label, double qty, Group group) {
        auto order = submit({no::Transact{qty}, label, ""}).handle.value();
        cohort_add(group, order);
        return order;
    }

    Order change(const Order& bid, const char* label, double qty) {
        return replace(bid, {no::Transact{qty}, label, ""}).successor.value();
    }

    void sell(const Order& opening, const char* label, double qty) {
        no::Request request{no::Reduce{no::ExplicitUnits{qty}}, label, ""};
        request.owner = no::BindOpening{opening, position_cycle_seq()};
        fill(submit(request).handle.value());
    }

    void fill(const Order& order) {
        const auto result = execute_current({order, NativeCurrentPriceRule::AsPresented});
        const auto& applied = std::get<no::ExecutionAppliedEvent>(result);
        fills.emplace_back(applied.opened_units, applied.closed_units);
    }

    std::vector<Units> fills;
private:
    std::function<void()> orders_;
};

void test_bound_reductions() {
    Groups host;
    host.play([&] {
        const auto a = host.cohort_open();
        const auto b = host.cohort_open();
        const auto c = host.cohort_open();
        host.cohort_open();
        const auto older = host.bid("older-pending", a);
        host.cancel(older);
        const auto root = host.bid("replace-root", a);
        host.cohort_add(b, root);
        const auto first = host.change(root, "replace-root", 2);
        host.fill(first);
        const auto later_a = host.bid("later-pending-a", a);
        host.cancel(later_a);
        host.fill(host.buy("direct-root", 3, b));
        const auto later_b = host.bid("later-pending-b", b);
        host.cancel(later_b);
        const auto last = host.buy("closing-root", 4, c);
        host.fill(last);
        CHECK(host.physical_position().lot_count == 3);
        CHECK(host.physical_position().signed_units == 9);
        CHECK(host.trade_count() == 0);
        host.cohort_remove(a, later_a);
        host.cohort_remove(b, later_b);
        host.sell(last, "close-direct", 4);
        CHECK(host.physical_position().lot_count == 2);
        host.cohort_remove(c, last);
        host.sell(first, "close-successor", 2);
        host.cohort_remove(a, older);
        host.cohort_remove(a, root);
        host.cohort_remove(b, root);
    });
    const std::vector<Groups::Units> expected{{2, 0}, {3, 0}, {4, 0}, {0, 4}, {0, 2}};
    CHECK(host.fills == expected);
    CHECK(host.trade_count() == 2);
    CHECK(host.physical_position().lot_count == 1);
    CHECK(host.physical_position().signed_units == 3);
}

void random_book(std::uint64_t seed, int rounds, int empty) {
    const auto draw = [&] {
        seed ^= seed << 13;
        seed ^= seed >> 7;
        seed ^= seed << 17;
        return seed;
    };
    Groups host;
    host.play([&] {
        const char* names[] = {"alpha", "beta", "gamma", "delta"};
        std::array<Groups::Group, 4> groups{};
        struct Lot {
            Groups::Order root, opening;
            std::size_t shared;
        };
        std::array<std::optional<Lot>, 4> held{};
        const auto gap = [&](int count) {
            for (int j = 0; j < count; ++j) host.cohort_open();
        };
        gap(empty);
        for (auto& group : groups) {
            gap(draw() % 4);
            group = host.cohort_open();
        }
        const auto close = [&](std::size_t slot) {
            auto& lot = held[slot];
            if (!lot) return;
            host.sell(lot->opening, "selected-close", 1);
            host.cohort_remove(groups[slot], lot->root);
            host.cohort_remove(groups[lot->shared], lot->root);
            lot.reset();
        };
        for (int r = 0; r < rounds; ++r) {
            gap(draw() % 4);
            const auto slot = draw() % 4;
            close(slot);
            const bool replace = r < 2 ? r == 1 : draw() % 2 != 0;
            const auto root = replace ? host.bid(names[slot], groups[slot])
                                      : host.buy(names[slot], 1, groups[slot]);
            const auto shared = (slot + 1 + draw() % 3) % 4;
            host.cohort_add(groups[shared], root);
            const auto opening = replace ? host.change(root, names[slot], 1) : root;
            host.fill(opening);
            held[slot] = Lot{root, opening, shared};

            const auto first = draw() % 4;
            const auto second = (first + 1 + draw() % 3) % 4;
            const auto canceled = host.bid("canceled-origin", groups[first]);
            host.cohort_add(groups[second], canceled);
            host.cancel(canceled);
            const auto waiting = groups[draw() % 4];
            const auto pending = host.bid("pending-origin", waiting);
            host.cohort_remove(groups[std::min(first, second)], canceled);
            host.cohort_remove(groups[std::max(first, second)], canceled);
            host.cancel(pending);
            if (draw() & 1) close(draw() % 4);
            host.cohort_remove(waiting, pending);
        }
        for (std::size_t i = 0; i < held.size(); ++i) close(i);
    });
    CHECK(host.physical_position().lot_count == 0);
    CHECK(host.native_working_requests().empty());
    CHECK(std::count(host.fills.begin(), host.fills.end(), Groups::Units{1, 0}) == rounds);
    CHECK(std::count(host.fills.begin(), host.fills.end(), Groups::Units{0, 1}) == rounds);
    CHECK(host.trade_count() == rounds);
}

void test_random_releases() {
    for (int i = 0; i < 64; ++i) random_book(2 * i + 3, 12 + i % 13, 8 + 3 * i);
    random_book(4353, 256, 4096);
}

struct Callbacks {
    pf_strategy_t host = nullptr;
    pf_native_callbacks_v1 table{};

    explicit Callbacks(void* user) {
        table.struct_size = sizeof table;
        table.version = PF_NATIVE_API_VERSION;
        table.user = user;
    }
    ~Callbacks() {
        if (host) strategy_native_host_free(host);
    }

    bool run(const std::vector<pf_bar_t>& bars, double capital, double tick, double fee) {
        host = strategy_native_host_create_v1(&table);
        if (!host) return false;
        pf_native_run_spec_v1 spec{};
        spec.struct_size = sizeof spec;
        spec.session_key = "orders";
        spec.run_number = 1;
        spec.input_tf = spec.script_tf = "5";
        spec.ticker = spec.tickerid = "1";
        spec.type = "crypto";
        spec.basecurrency = spec.currency = "";
        spec.description = spec.volumetype = spec.chart_timezone = "";
        spec.timezone = "UTC";
        spec.session = "24x7";
        spec.initial_capital = capital;
        spec.point_value = spec.account_fx = 1;
        spec.price_tick = tick;
        spec.fee_kind = PF_NATIVE_FEE_PERCENT;
        spec.fee_value = fee;
        spec.allowed_open_directions = PF_NATIVE_OPEN_DIRECTIONS_BOTH;
        return strategy_configure_native_v1(host, &spec) == 0 &&
               strategy_native_run_v1(host, bars.data(), static_cast<int>(bars.size()),
                                      nullptr) == PF_NATIVE_OK;
    }
};

pf_native_request_v1 request() {
    pf_native_request_v1 order{};
    order.struct_size = sizeof order;
    order.version = PF_NATIVE_API_VERSION;
    return order;
}

void test_proposed_transactions() {
    struct State {
        Callbacks callbacks{this};
        int bar = 0;
        std::uint64_t buy = 0, sell = 0, extra = 0;
        bool opened = false, reduced = false;
    } state;
    state.callbacks.table.on_bar = [](void* user, const pf_bar_t*, const pf_native_decision_v1*) {
        auto& s = *static_cast<State*>(user);
        const int i = s.bar++;
        if (i != 0 && i != 2 && i != 3) return 0;
        auto order = request();
        order.intent = PF_NATIVE_INTENT_TRANSACT;
        order.trigger = PF_NATIVE_TRIGGER_MARKET;
        order.intent_value = i == 0 ? 2 : i == 2 ? -1 : 1;
        auto* target = i == 0 ? &s.buy : i == 2 ? &s.sell : &s.extra;
        CHECK(strategy_native_submit_v1(s.callbacks.host, &order, target, nullptr) == PF_NATIVE_OK);
        return 0;
    };
    state.callbacks.table.on_precommit = [](void* user, const pf_native_precommit_view_v1* v,
                                            std::uint32_t* verdict) -> int {
        auto& s = *static_cast<State*>(user);
        if (v->incarnation == s.buy) {
            s.opened = true;
            CHECK(v->raw_price == 101 && v->resolved_price == 101);
            CHECK(v->signed_units_after == 2 && v->resulting_lot_count == 1);
            CHECK(v->marked_equity == 10000 && v->closed_row_count == 0);
            *verdict = PF_NATIVE_PRECOMMIT_ADMIT;
        } else if (v->incarnation == s.sell) {
            s.reduced = true;
            CHECK(v->closed_row_count == 1 && v->inspected_closed_units == 1);
            CHECK(v->closed_row_count && v->closed_row_pnl && v->closed_row_pnl[0] == 2);
            *verdict = PF_NATIVE_PRECOMMIT_REFUSE;
        } else {
            *verdict = 77;
        }
        return PF_NATIVE_ANSWER_PROVIDED;
    };
    std::vector<pf_bar_t> bars;
    for (int i = 0; i < 6; ++i) {
        const double x = 100 + i;
        bars.push_back({x, x + 2, x - 1, x + 1, 5, 300000LL * i});
    }
    CHECK(state.callbacks.run(bars, 10000, 0.01, 0));
    CHECK(state.opened && state.reduced);
}

using Fill = std::tuple<std::int64_t, double, double, double, double, std::size_t>;

class Checkpoint final : public source::PineStrategyHost {
public:
    explicit Checkpoint(bool recalc) {
        auto config = settings(1, false, false);
        config.initial_capital = 10000;
        config.default_qty_value = 2;
        config.margin_long = config.margin_short = 0;
        config.calc_on_order_fills = recalc;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(1);
        set_broker_state_hash_recording(true);
    }

    void on_source_bar(const Bar&) override {
        const int i = pine_bar_index();
        if (i == previous_) return;
        previous_ = i;
        if (i == 0) {
            for (int j = 0; j < 17; ++j) {
                const auto name = "cold-" + std::to_string(j);
                strategy_exit("exit-" + name, name, 150, 50);
            }
        }
        if (i == 4) {
            boundary = live_position_size();
            strategy_entry("held", true, 99, na, 2, "opening");
        }
        if (i >= 4 && i <= 8)
            strategy_exit("protect", "held", i < 6 ? 140 : 110, 60,
                          na, na, na, 50, "protective");
        if (i == 9) strategy_close("held", "remainder");
        if (i == 11) strategy_entry("short", false, na, na, 1, "short-opening");
        if (i == 14) strategy_close("short", "short-close");
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        fills.emplace_back(e.effective_time_ms(), e.raw_price, e.resolved_price,
                           e.opened_units, e.closed_units, e.closed_trade_count);
    }

    double boundary = na;
    std::vector<Fill> fills;
private:
    int previous_ = -1;
};

void test_flat_checkpoint() {
    auto bars = minutes(18);
    for (auto& bar : bars) bar.high = bar.low = 100;
    bars[5].low = 98;
    bars[7].high = 112;
    const std::vector<Fill> expected{
        {time_at(5), 99, 99, 2, 0, 0},
        {time_at(7), 110, 110, 0, 1, 1},
        {time_at(10), 100, 100, 0, 1, 1},
        // A sale from flat opens a short lot, and opened units carry its sign
        // (docs/order-machine.md:552, :597).
        {time_at(12), 100, 100, -1, 0, 0},
        {time_at(15), 100, 100, 0, 1, 1}
    };
    for (bool recalc : {false, true}) {
        for (bool resume : {false, true}) {
            Checkpoint host(recalc);
            if (resume) {
                bool ok = host.stream_begin(bars.data(), 4, "1", "1");
                if (recalc) {
                    // The stream host rejects calculation
                    // after fills when preparing a stream, before warmup starts.
                    CHECK(!ok);
                    CHECK(host.last_error() == "native stream requires close-only calculation; "
                                               "calc_on_order_fills is unsupported");
                    CHECK(!host.stream_push_bar(bars[4]));
                    CHECK(!host.stream_end());
                    continue;
                }
                for (std::size_t i = 4; ok && i < bars.size(); ++i)
                    ok = host.stream_push_bar(bars[i]);
                CHECK(ok && host.stream_end());
            } else {
                host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
            }
            std::fprintf(stderr, "last_error: %s\n", host.last_error().c_str());
            CHECK(host.last_error().empty());
            CHECK(host.boundary == 0);
            CHECK(host.fills == expected);
            if (host.fills != expected) {
                const auto describe = [](const std::vector<Fill>& fills, std::size_t i) {
                    if (i >= fills.size()) return std::string("missing");
                    const auto& [time, raw, price, opened, closed, rows] = fills[i];
                    char text[256];
                    std::snprintf(text, sizeof text,
                                  "(time_ms=%lld raw=%.17g resolved=%.17g opened=%.17g "
                                  "closed=%.17g rows=%zu)",
                                  static_cast<long long>(time), raw, price, opened, closed, rows);
                    return std::string(text);
                };
                for (std::size_t i = 0; i < std::max(host.fills.size(), expected.size()); ++i) {
                    const bool missing = i >= host.fills.size() || i >= expected.size();
                    const bool differs = missing || host.fills[i] != expected[i];
                    std::fprintf(stderr, "%s recalc=%d fill[%zu] %sactual(n=%zu)=%s expected(n=%zu)=%s\n",
                                 resume ? "stream" : "batch", recalc, i,
                                 missing ? "DIFF NOT COMPARED: missing fill " : differs ? "DIFF " : "",
                                 host.fills.size(), describe(host.fills, i).c_str(),
                                 expected.size(), describe(expected, i).c_str());
                }
            }
            CHECK(host.live_position_size() == 0);
            CHECK(host.trade_count() == 3);
            ReportC report{};
            host.fill_report(&report);
            CHECK(report.net_profit == 12);
            if (comparable("checkpoint trades", report.trades ? report.trades_len : 0, 3)) {
                const auto row = [&](int index, int in, int out, bool buy,
                                     double entry, double exit, double profit) {
                    const auto& t = report.trades[index];
                    CHECK(t.entry_bar_index == in && t.entry_time == time_at(in));
                    CHECK(t.exit_bar_index == out && t.exit_time == time_at(out));
                    CHECK(t.entry_price == entry && t.exit_price == exit);
                    CHECK(t.is_long == buy && t.qty == 1 && !t.open_at_end);
                    CHECK(t.pnl == profit && t.commission == 0);
                };
                row(0, 5, 7, true, 99, 110, 11);
                row(1, 5, 10, true, 99, 100, 1);
                row(2, 12, 15, false, 100, 100, 0);
            }
            BacktestEngine::free_report(&report);
        }
    }
}

struct RandomOrders {
    Callbacks callbacks{this};
    k3_book::Rng rng;
    std::vector<std::uint64_t> accepted;
    int consultations = 0;
    int excursions = 0;

    RandomOrders(std::uint64_t seed, bool admit, bool measure) : rng(seed) {
        auto& table = callbacks.table;
        table.on_bar = [](void* user, const pf_bar_t* bar, const pf_native_decision_v1*) {
            auto& s = *static_cast<RandomOrders*>(user);
            if (!s.accepted.empty() && s.rng.percent(30)) {
                const auto i = s.rng.below(static_cast<int>(s.accepted.size()));
                strategy_native_cancel_v1(s.callbacks.host, s.accepted[i]);
                s.accepted.erase(s.accepted.begin() + i);
            }
            const int count = s.rng.between(0, 2);
            for (int i = 0; i < count; ++i) s.place(bar->close);
            return 0;
        };
        table.on_applied = [](void* user, const pf_native_applied_v1* fill,
                              const pf_native_decision_v1*) {
            auto& s = *static_cast<RandomOrders*>(user);
            if (s.rng.percent(30)) s.place(fill->resolved_price);
            return 0;
        };
        if (admit) {
            table.on_precommit = [](void* user, const pf_native_precommit_view_v1*,
                                    std::uint32_t*) -> int {
                ++static_cast<RandomOrders*>(user)->consultations;
                return PF_NATIVE_ANSWER_DEFAULT;
            };
        }
        if (measure) {
            table.on_lot_excursion = [](void* user, const pf_native_lot_excursion_v1* lot,
                                        double* high, double* low) {
                const double offset = ++static_cast<RandomOrders*>(user)->excursions % 7;
                const double move = std::abs((lot->fill_price - lot->entry_price) * lot->closed_qty);
                *high = move + offset;
                *low = move / 2 + offset;
                return 1;
            };
        }
    }

    void place(double reference) {
        auto order = request();
        order.label = "c-table";
        const bool buy = rng.percent(50);
        const int intent = rng.below(100);
        if (intent < 65) {
            order.intent = PF_NATIVE_INTENT_TRANSACT;
            order.intent_value = (buy ? 1 : -1) * rng.between(1, 3);
        } else if (intent < 80) {
            order.intent = PF_NATIVE_INTENT_FLATTEN;
        } else {
            order.intent = PF_NATIVE_INTENT_REDUCE;
            order.reduce_size = PF_NATIVE_REDUCE_EXPLICIT_UNITS;
            order.intent_value = 1;
        }
        const int ticks = rng.percent(15) ? -rng.between(1, 4) : rng.between(1, 30);
        const double distance = (buy ? 0.25 : -0.25) * ticks;
        const int trigger = rng.below(100);
        if (trigger < 30) {
            order.trigger = PF_NATIVE_TRIGGER_MARKET;
        } else if (trigger < 65) {
            order.trigger = PF_NATIVE_TRIGGER_LIMIT;
            order.p1 = reference - distance;
        } else {
            order.trigger = PF_NATIVE_TRIGGER_STOP;
            order.p1 = reference + distance;
        }
        std::uint64_t id = 0;
        if (strategy_native_submit_v1(callbacks.host, &order, &id, nullptr) == PF_NATIVE_OK)
            accepted.push_back(id);
    }
};

auto trade_fields(const Trade& t) {
    return std::tie(t.entry_time, t.exit_time, t.entry_price, t.exit_price, t.qty,
                    t.pnl, t.commission, t.max_runup, t.max_drawdown);
}

void test_default_callback() {
    for (std::uint64_t seed = 83001; seed < 83011; ++seed) {
        k3_book::BookConfig config;
        config.seed = seed;
        config.bars = 120;
        const auto tape = k3_book::make_tape(config);
        std::vector<pf_bar_t> bars;
        for (const auto& b : tape.bars)
            bars.push_back({b.open, b.high, b.low, b.close, b.volume, b.timestamp});
        for (bool measure : {false, true}) {
            RandomOrders absent(seed, false, measure);
            RandomOrders admitting(seed, true, measure);
            const bool first = absent.callbacks.run(bars, 1000000, 0.25, 0.05);
            const bool second = admitting.callbacks.run(bars, 1000000, 0.25, 0.05);
            if (!first || !second || !admitting.consultations) {
                ++failures;
                std::fprintf(stderr, "NOT COMPARED callback runs: completed %d and %d, "
                                     "consultations %d and %d\n", first, second,
                             absent.consultations, admitting.consultations);
                continue;
            }
            const auto& a = *static_cast<BacktestEngine*>(absent.callbacks.host);
            const auto& b = *static_cast<BacktestEngine*>(admitting.callbacks.host);
            if (!comparable("callback trades", a.trade_count(), b.trade_count())) continue;
            for (int i = 0; i < a.trade_count(); ++i)
                CHECK(trade_fields(a.get_trade(i)) == trade_fields(b.get_trade(i)));
        }
    }
}
} // namespace

int main() {
    test_distinct_entries();
    test_bound_reductions();
    test_random_releases();
    test_repeated_names();
    test_waiting_entry();
    test_alternating_names();
    test_changing_exits();
    test_one_reached_bracket();
    test_proposed_transactions();
    test_default_callback();
    test_flat_checkpoint();
    std::printf("%d checks, %d failures\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
