#include "waiting_exit_fixture.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace {
using namespace waiting_exit;

void require_count(const char* what, int actual, int expected) {
    if (actual != expected)
        throw std::runtime_error(std::string(what) + ": expected " + std::to_string(expected)
                                 + ", got " + std::to_string(actual));
}

void completed(const source::PineStrategyHost& host) {
    if (!host.last_error().empty())
        throw std::runtime_error("expected a clean run, got " + host.last_error());
    require_count("run status", host.last_run_status(), 0);
}

template<std::size_t N>
auto quarter_hours() {
    auto tape = bars<N>();
    for (std::size_t i = 0; i < N; ++i)
        tape[i].timestamp = 1704067200000LL + static_cast<std::int64_t>(i) * 900000;
    return tape;
}

struct GuardPrices {
    int requests = 0, limits = 0, stops = 0;
};

class GuardHost : public Host {
public:
    using Host::Host;

    GuardPrices prices() const {
        GuardPrices result;
        // Rule 11 gives each price a place of its own.
        link_.standing_orders([&](const auto& order) {
            if (order.id == "Guard") {
                ++result.requests;
                result.limits += std::isfinite(order.limit);
                result.stops += std::isfinite(order.stop);
            }
            return true;
        });
        return result;
    }
};

enum class Opener { Market, Held, Replace, Twice, Zero, TwoLots };

struct Turn {
    const char* name;
    Opener opener;
    int cap = 1;
    bool any = true;
    bool distinct = false;
    bool reissue = false;
};

class NamedBracket final : public GuardHost {
public:
    NamedBracket(Turn turn, int side) : GuardHost(turn.any, turn.cap), turn(turn), side(side) {}

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        const bool resting = turn.opener != Opener::Market && turn.opener != Opener::Held;
        if (bar == 0 && resting) {
            strategy_entry("Entry", side < 0, 100 + side * 6, absent, 5);
            attach();
            if (turn.opener == Opener::TwoLots)
                strategy_entry("First", side < 0, absent, absent, 2);
        }
        if (bar == 1) {
            if (turn.opener == Opener::Twice)
                strategy_entry("Entry", side < 0, 100 + side * 7, absent, 5);
            strategy_entry("Entry", side < 0, absent, absent, 5);
            if (turn.opener == Opener::Market) attach();
        }
        if (bar == 3 && turn.opener == Opener::Held) attach();
        if (bar == 5) {
            const auto before = prices();
            require_count("limits before the turn", before.limits, 1);
            require_count("stops before the turn", before.stops, 1);
            strategy_entry(next(), side > 0, absent, absent, 3);
        }
        if (bar == 6 && turn.reissue)
            strategy_exit("Guard", next(), 100 + side * 14, 100 - side * 20);
        if (bar == 11) strategy_close(next());
    }

    void check(Checks& checks) const {
        require_count("turns at the open", turns, 1);
        checks.equal("working limits at the turn", at_turn.limits, 0);
        checks.equal("working stops at the turn", at_turn.stops, 0);
    }

private:
    const char* next() const { return turn.distinct ? "Other" : "Entry"; }

    void attach() {
        const bool zero = turn.opener == Opener::Zero;
        strategy_exit("Guard", "Entry", zero && side > 0 ? 0 : 100 - side * 10,
                      zero && side < 0 ? 0 : 100 + side * 10);
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label != next() || fill.interval_index() != 6) return;
        if (fill.cursor.point.path_phase != NativePathPhase::Open || fill.resolved_price != 103
            || fill.closed_units != (turn.opener == Opener::TwoLots ? 7 : 5)
            || fill.opened_units != side * 3) return;
        ++turns;
        at_turn = prices();
    }

    const Turn turn;
    const int side;
    int turns = 0;
    GuardPrices at_turn;
};

int named_brackets() {
    auto tape = quarter_hours<14>();
    tape[2] = {99, 102, 98, 101, 1000, tape[2].timestamp};
    tape[6] = {103, 105, 97, 100, 1000, tape[6].timestamp};
    for (int i = 7; i <= 11; ++i)
        tape[i] = {100, 112, 88, 100, 1000, tape[i].timestamp};
    tape[8] = {100, 115, 85, 100, 1000, tape[8].timestamp};
    tape[12] = {87, 101, 86, 99, 1000, tape[12].timestamp};
    const Turn cases[] = {
        {"attached", Opener::Market},
        {"attached with room for two", Opener::Market, 2},
        {"attached after the fill", Opener::Held},
        {"attached with another name", Opener::Market, 1, true, true},
        {"attached with first in first out", Opener::Market, 1, false},
        {"attached then reissued", Opener::Market, 1, true, false, true},
        {"replaced", Opener::Replace},
        {"replaced with a zero level", Opener::Zero},
        {"replaced then reissued", Opener::Replace, 1, true, false, true},
        {"replaced beside an older lot", Opener::TwoLots, 2},
        {"replaced with first in first out", Opener::Replace, 1, false},
        {"replaced with room for two", Opener::Replace, 2},
        {"replaced twice", Opener::Twice},
        {"replaced with another name", Opener::Replace, 1, true, true},
    };
    int status = 0;
    for (const auto& turn : cases) {
        for (int side : {-1, 1}) {
            const auto name = std::string(turn.name) + (side > 0 ? " into long" : " into short");
            status = std::max(status, compare(name.c_str(), [&](Checks& checks) {
                NamedBracket host(turn, side);
                host.run(tape.data(), static_cast<int>(tape.size()), "15", "15", false);
                completed(host);
                host.check(checks);
            }));
        }
    }
    return status;
}

enum class Opening { Market, Pair, Priced };

class NoParent final : public GuardHost {
public:
    explicit NoParent(Opening opening) : GuardHost(true), opening(opening) {}

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            strategy_exit("Guard", "", 120, opening == Opening::Pair ? 80 : absent);
            at_call = prices().requests;
            strategy_order("Park", true, 1, 50);
        }
        if (pine_bar_index() == 1) {
            before_entry = prices().requests;
            pending = projected("Guard");
            strategy_entry("X", true, opening == Opening::Priced ? 96 : absent, absent, 3);
        }
    }

    int at_call = -1, before_entry = -1, pending = -1, openings = 0, live = -1;

private:
    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label != "X" || fill.interval_index() != 2
            || fill.cursor.point.path_phase != NativePathPhase::Open
            || fill.resolved_price != (opening == Opening::Priced ? 95 : 100)
            || fill.opened_units != 3 || fill.closed_units != 0) return;
        ++openings;
        live = prices().requests;
    }

    const Opening opening;
};

int targetless_guards() {
    int status = 0;
    for (auto opening : {Opening::Market, Opening::Pair, Opening::Priced}) {
        const auto name = opening == Opening::Pair ? "bracket before any order" :
                          opening == Opening::Priced ? "limit before a priced entry" :
                          "limit before a market entry";
        status = std::max(status, compare(name, [&](Checks& checks) {
            auto tape = bars<4>();
            if (opening == Opening::Priced)
                tape[2] = {95, 96, 94, 95, 1000, tape[2].timestamp};
            NoParent host(opening);
            host.run(tape.data(), static_cast<int>(tape.size()));
            completed(host);
            require_count("entry fills at the open", host.openings, 1);
            // Rule 9:358–360. No lot or order existed when the exit was called.
            checks.equal("working guard at the call", host.at_call, 0);
            checks.equal("working guard before entry", host.before_entry, 0);
            checks.equal("pending guard before entry", host.pending, 0);
            // Rules 9:358–360 and 16:552–555. Neither opening can acquire that exit.
            checks.equal("live guard requests at the opening", host.live, 0);
        }));
    }
    return status;
}

template<class Read>
void pending_rows(const source::PineStrategyHost& host, Read read) {
    const auto& view = host.pending_intent_view();
    const int count = view.size();
    need(count >= 0, "expected a readable pending book, got a negative size");
    for (int i = 0; i < count; ++i) {
        pf_pending_order_v1_t row{};
        require_count("pending read status", view.copy_v1(i, &row), 0);
        require_count("pending version", static_cast<int>(row.struct_version), PF_PENDING_ORDER_STRUCT_VERSION);
        require_count("pending size", static_cast<int>(row.size), static_cast<int>(sizeof(row)));
        read(row, i);
    }
}

class MarginObserver : public source::PineStrategyHost {
protected:
    // Rule 21:716–719,767. Count issues, including calls that never trade.
    std::string margin_call_id(std::uint64_t number) const override {
        ++issued;
        return source::PineStrategyHost::margin_call_id(number);
    }

    mutable int issued = 0;
};

struct StopEntry {
    const char* name;
    bool buy;
    double units;
    int sent;
};

class GlobalLimit final : public MarginObserver {
public:
    explicit GlobalLimit(StopEntry stop) : stop(stop) {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.pyramiding = 2;
        config.slippage = 1;
        config.close_entries_rule_any = true;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == stop.sent)
            strategy_entry("Stop", stop.buy, absent, stop.buy ? 103 : 97, stop.units);
        if (bar == 1) strategy_entry("Held", false, absent, absent, 80);
        if (bar == 2) strategy_exit("Guard", "", 60, absent);
        if (bar == 3) {
            strategy_order("Park", true, 1, 10);
            pending_rows(*this, [&](const auto& row, int) {
                if (std::string(row.id) != "Guard") return;
                ++guards;
                from = row.from_entry;
                created_side = row.created_position_side;
                guard_cycle = row.created_position_cycle_seq;
                limit = row.limit_price;
            });
        }
    }

    void check(Checks& checks) const {
        require_count("original short fills", shorts, 1);
        require_count("global limits before the gap", guards, 1);
        checks.equal("entry scope", from, "");
        checks.equal("limit", limit, 60);
        checks.equal("side at creation", created_side, static_cast<int>(PositionSide::SHORT));
        checks.equal("on the original short", guard_cycle, held_cycle);
        if (stop.buy) {
            require_count("buy stops filled at the gap", gap_buys, 1);
            // Rules 2:210–215 and 21:699–708. The high follows the opening buy.
            checks.equal("margin requests before the gap buy", before_buy, 0);
        }
    }

private:
    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label == "Stop" && fill.interval_index() == 4
            && fill.cursor.point.path_phase == NativePathPhase::Open && fill.resolved_price == 104.25) {
            ++gap_buys;
            before_buy = issued;
        }
        if (fill.request().label != "Held" || fill.interval_index() != 2
            || fill.opened_units != -80 || fill.resolved_price != 99.75
            || fill.cycle_after == fill.cycle_before) return;
        ++shorts;
        held_cycle = fill.cycle_after;
    }

    const StopEntry stop;
    int gap_buys = 0, before_buy = -1;
    int shorts = 0, guards = 0, created_side = -1;
    std::int64_t held_cycle = 0, guard_cycle = 0;
    double limit = absent;
    std::string from;
};

int global_limits() {
    const StopEntry cases[] = {
        {"buy stop placed flat", true, 82, 0},
        {"buy stop placed short", true, 2, 2},
        {"sell stop adds to short", false, 2, 0},
        {"buy stop reduces short", true, 78, 0},
    };
    int status = 0;
    for (const auto& stop : cases) {
        status = std::max(status, compare(stop.name, [&](Checks& checks) {
            auto tape = bars<6>();
            for (auto& bar : tape) bar.high = bar.low = 100;
            tape[4] = stop.buy ? Bar{104, 125, 102, 104, 1000, tape[4].timestamp}
                               : Bar{96, 98, 94, 96, 1000, tape[4].timestamp};
            GlobalLimit host(stop);
            host.run(tape.data(), static_cast<int>(tape.size()));
            completed(host);
            host.check(checks);
        }));
    }
    return status;
}

struct Fill {
    std::string name;
    int bar;
    bool at_open;
    double price, opened, closed;

    explicit Fill(const no::ExecutionAppliedEvent& fill)
        : name(fill.request().label), bar(fill.interval_index()),
          at_open(fill.cursor.point.path_phase == NativePathPhase::Open),
          price(fill.resolved_price), opened(fill.opened_units), closed(fill.closed_units) {}

    void check_open(Checks& checks, int index, double quote) const {
        checks.equal("fill bar", bar, index);
        checks.equal("at the open", at_open, true);
        checks.equal("opening price", price, quote);
    }
};

class MagnifiedStop final : public MarginObserver {
public:
    MagnifiedStop() {
        source::PineStrategyConfig config;
        config.initial_capital = 5000;
        config.pyramiding = 2;
        config.close_entries_rule_any = true;
        config.margin_long = config.margin_short = 50;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 160;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("Stop", false, absent, 97, 82);
        if (pine_bar_index() == 1) strategy_entry("Held", true, absent, 100);
    }

    void check(Checks& checks) const {
        require_count("fills across the two opens", static_cast<int>(fills.size()), 2);
        const auto& held = fills.front();
        held.check_open(checks, 2, 100);
        checks.equal("long entry", held.name, "Held");
        checks.equal("long opened", held.opened, 80);
        // Rules 2:210–215 and 21:699–708. Neither open can see the later low.
        checks.equal("margin requests before the long opened", before_held, 0);
        const auto& gap = fills.back();
        gap.check_open(checks, 2, 96);
        checks.equal("gap sale", gap.name, "Stop");
        checks.equal("long closed", gap.closed, 80);
        checks.equal("short opened", gap.opened, -2);
        checks.equal("margin requests before the gap sale", before_stop, 0);
    }

private:
    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label == "Held") before_held = issued;
        if (fill.request().label == "Stop") before_stop = issued;
        fills.emplace_back(fill);
    }

    int before_held = -1, before_stop = -1;
    std::vector<Fill> fills;
};

int magnified_stop() {
    return compare("long before the smaller opening gap", [](Checks& checks) {
        auto tape = bars<8>();
        for (auto& bar : tape) bar.high = bar.low = 100;
        tape[5] = {96, 98, 50, 96, 1000, tape[5].timestamp};
        MagnifiedStop host;
        host.run(tape.data(), static_cast<int>(tape.size()), "1", "2", true, 4,
                 MagnifierDistribution::ENDPOINTS);
        completed(host);
        host.check(checks);
    });
}

class FlatStop final : public MarginObserver {
public:
    FlatStop() {
        source::PineStrategyConfig config;
        config.initial_capital = 10000;
        config.slippage = 1;
        config.margin_long = config.margin_short = 100;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar&) override {
        switch (pine_bar_index()) {
        case 0: strategy_entry("Seed", false, absent, absent, 1); break;
        case 1:
            strategy_close("Seed");
            strategy_entry("Flip", true, absent, 103, 2);
            break;
        case 2: strategy_entry("Short", false, absent, absent, 80); break;
        }
    }

    void check(Checks& checks) const {
        require_count("fills on the gap bar", static_cast<int>(fills.size()), 2);
        // Rules 4:250–254 and 6:294–299. The earlier close left two to buy.
        const auto& flip = fills.front();
        checks.equal("first fill", flip.name, "Flip");
        flip.check_open(checks, 4, 104.25);
        checks.equal("short covered at the open", flip.closed, 2);
        checks.equal("long opened at the open", flip.opened, 0);
        checks.equal("short left at the open", position, -78);
        // Rules 2:210–215 and 21:699–709,728. Only the later high needs a call.
        checks.equal("calls before the stop", before_flip, 0);
        checks.equal("calls issued", issued, 1);
        const auto& call = fills.back();
        checks.equal("next fill", call.name, "Margin call 0"); // The first issued call, numbered from zero.
        checks.equal("margin buy price", call.price, 125.25);
        checks.equal("short covered at the high", call.closed, 52);
    }

private:
    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.interval_index() != 4) return;
        if (fill.request().label == "Flip") {
            before_flip = issued;
            position = physical_position().signed_units;
        }
        fills.emplace_back(fill);
    }

    int before_flip = -1;
    double position = absent;
    std::vector<Fill> fills;
};

int flat_stop() {
    return compare("stop placed after the seed close", [](Checks& checks) {
        auto tape = bars<6>();
        for (auto& bar : tape) bar.high = bar.low = 100;
        tape[4] = {104, 125, 102, 104, 1000, tape[4].timestamp};
        FlatStop host;
        host.run(tape.data(), static_cast<int>(tape.size()));
        completed(host);
        host.check(checks);
    });
}

enum class Start { Flat, Held, Together };

class MarketBracket final : public source::PineStrategyHost {
public:
    MarketBracket(Start start, int side) : start(start), side(side) {
        attach_pine_execution_adapter();
        source::PineStrategyConfig config;
        config.initial_capital = 10000000;
        config.pyramiding = 0;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if ((i == 0 && start == Start::Held) || (i == 2 && start == Start::Together))
            strategy_entry(entry(-side), side < 0);
        if (i == 2) {
            strategy_entry(entry(side), side > 0);
            strategy_exit(bracket(-side), entry(-side),
                          bar.close * (1 - side * 0.5), bar.close * (1 + side * 0.5));
            strategy_exit(bracket(side), entry(side), bar.close + side * 2, bar.close - side * 2);
        }
        if (i == 3 && live_position_size() != 0) strategy_close_all();
    }

    void check(Checks& checks, bool profit) const;

private:
    static const char* entry(int direction) { return direction > 0 ? "Long" : "Short"; }
    static const char* bracket(int direction) { return direction > 0 ? "XL" : "XS"; }

    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        if (fill.request().label == "Long" || fill.request().label == "Short")
            entries.emplace_back(fill);
    }

    const Start start;
    const int side;
    std::vector<Fill> entries;
};

void MarketBracket::check(Checks& checks, bool profit) const {
    const bool prior = start != Start::Flat;
    require_count("market entries", static_cast<int>(entries.size()), prior ? 2 : 1);
    const auto& last = entries.back();
    last.check_open(checks, 3, 100);
    if (prior) entries.front().check_open(checks, start == Start::Held ? 1 : 3, 100);

    // Rules 4:250–254 and 13:463–468. At one open the buy goes first,
    // even when it was sized against a sale that has not filled yet.
    const bool partial = start == Start::Together && side > 0;
    if (prior) {
        const auto& first = entries.front();
        checks.equal("first entry", first.name, start == Start::Together ? "Long" : entry(-side));
        checks.equal("first opening", first.opened, partial ? 2 : -side);
        checks.equal("closed from flat", first.closed, 0);
    }
    checks.equal("last entry", last.name, start == Start::Together ? "Short" : entry(side));
    checks.equal("units opened", last.opened, partial ? 0 : side);
    checks.equal("units closed", last.closed, prior ? 1 : 0);

    // Rules 13:463–468 and 15:539–545. A sale of one from two precedes
    // the bracket's exit of the remaining unit on the same bar.
    int named = 0, rows = 0;
    for (int i = 0; i < report_trade_count(); ++i) {
        const auto trade = get_report_trade(i);
        if (trade.entry_id != entry(side)) continue;
        ++rows;
        if (partial && rows == 1) {
            checks.equal("first exit", trade.exit_id, "Short");
            checks.equal("partial close bar", trade.exit_bar_index, 3);
            checks.equal("partial close price", trade.exit_price, 100);
            checks.equal("partial close units", trade.qty, 1);
            continue;
        }
        if (trade.exit_id != bracket(side)) continue;
        ++named;
        checks.equal("closed by the bracket", trade.exit_from_bracket && !trade.open_at_end, true);
        checks.equal("long trade", trade.is_long, side > 0);
        checks.equal("entry bar", trade.entry_bar_index, 3);
        checks.equal("exit bar", trade.exit_bar_index, 3);
        checks.equal("entry time", trade.entry_time, 1704069900000LL);
        checks.equal("exit time", trade.exit_time, 1704069900000LL);
        checks.equal("closed quantity", trade.qty, 1);
        checks.equal("entry price", trade.entry_price, 100);
        checks.equal("exit price", trade.exit_price, 100 + side * (profit ? 2 : -2));
        checks.equal("profit", trade.pnl, profit ? 2 : -2);
        checks.equal("commission", trade.commission, 0);
    }
    checks.equal("rows for the bracket entry", rows, partial ? 2 : 1);
    checks.equal("named bracket exits", named, 1);
    checks.equal("remaining units", live_position_size(), 0);
}

int market_brackets() {
    int status = 0;
    for (auto start : {Start::Flat, Start::Held, Start::Together}) {
        for (int side : {-1, 1}) {
            for (bool profit : {false, true}) {
                std::string name = start == Start::Flat ? "from flat" :
                                   start == Start::Held ? "from a holding" : "at the same open";
                name += side > 0 ? " long" : " short";
                name += profit ? " limit" : " stop";
                status = std::max(status, compare(name.c_str(), [&](Checks& checks) {
                    auto tape = quarter_hours<6>();
                    if ((side > 0) == profit) tape[3].high = 103;
                    else tape[3].low = 97;
                    MarketBracket host(start, side);
                    host.run(tape.data(), static_cast<int>(tape.size()), "15", "15");
                    completed(host);
                    host.check(checks, profit);
                }));
            }
        }
    }
    return status;
}

struct Signal {
    const char* name;
    std::optional<QtyType> type;
    double amount, open, margin;
    double units, final_position;
};

struct Pending {
    int stops = 0, sells = 0;
    int placement_side = -1;
    std::string parent;
    double stop = absent, opening_units = absent;
    bool asleep = false, market_sell = false;

    void check_stop(Checks& checks) const {
        require_count("protective stops", stops, 1);
        checks.equal("stop parent", parent, "L");
        checks.equal("stop price", stop, 58);
        checks.equal("stop asleep", asleep, false);
    }
};

class TypedTurn final : public source::PineStrategyHost {
public:
    explicit TypedTurn(Signal signal) : signal(signal) {
        source::PineStrategyConfig config;
        config.initial_capital = 3030;
        config.calc_on_order_fills = true;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 3;
        config.margin_long = config.margin_short = signal.margin;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.125);
        set_syminfo_pointvalue(4);
        set_syminfo_metadata("qty_step", 0.5);
        need(set_account_currency_fx_scalar(1.25), "expected rate 1.25 accepted, got refusal");
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i == 0)
            strategy_entry("L", true, absent, absent, 1.5, "", "", 0, static_cast<int>(QtyType::FIXED));
        if (i == 2) strategy_exit("X", "L", absent, 58);
        if (i == 3) {
            ++signals;
            signal_quote = bar.close;
            signal_equity = native_marked_equity(signal_quote);
            before = read_orders();
            before_call = working_stops();
            if (signal.type)
                strategy_entry("R", false, absent, absent, signal.amount, "", "", 0,
                               static_cast<int>(*signal.type));
            after_call = working_stops();
            held_after_call = physical_position().signed_units;
        }
        // Rule 3 puts the closing calculation after any fill calculation.
        if (i == 4) {
            after = read_orders();
            closing_units = physical_position().signed_units;
        }
    }

    void check(Checks& checks) const;

private:
    int working_stops() const {
        int count = 0;
        link_.standing_orders([&](const auto& order) {
            if (order.id == "X" && std::isfinite(order.stop)) ++count;
            return true;
        });
        return count;
    }

    void snapshot_script_state() override {
        const auto point = current_execution_point();
        if (!point || point->decision.coordinate.interval_index != 4
            || point->decision.coordinate.path_phase != NativePathPhase::Open
            || point->decision.coordinate.provenance != NativePriceProvenance::ModeledOHLCOpen) return;
        ++opens;
        open_quote = point->price;
        open_equity = native_marked_equity(open_quote);
        at_open = working_stops();
        opening = read_orders();
    }

    Pending read_orders() const {
        Pending result;
        pending_rows(*this, [&](const auto& row, int index) {
            const std::string id = row.id;
            if (id == "X") {
                ++result.stops;
                result.parent = row.from_entry;
                result.stop = row.stop_price;
                result.asleep = row.legs_suspension_present != 0;
            }
            if (id == "R") {
                ++result.sells;
                result.placement_side = row.created_position_side;
                result.market_sell = !row.is_long && std::isnan(row.limit_price)
                                   && std::isnan(row.stop_price);
                int close_only, partition;
                require_count("opening size read",
                              probe_fill_qty(index, signal.open, &result.opening_units,
                                             &close_only, &partition), 0);
            }
        });
        return result;
    }

    void on_native_applied_event(const no::ExecutionAppliedEvent& fill,
                                 const NativeDecisionContext&) override {
        fills.emplace_back(fill);
    }

    const Signal signal;
    int signals = 0, opens = 0;
    int before_call = -1, after_call = -1, at_open = -1;
    double held_after_call = absent;
    double signal_quote = absent, signal_equity = absent;
    double open_quote = absent, open_equity = absent, closing_units = absent;
    Pending before, opening;
    std::optional<Pending> after;
    std::vector<Fill> fills;
};

void TypedTurn::check(Checks& checks) const {
    require_count("signals", signals, 1);
    require_count("opening observations", opens, 1);
    need(after.has_value(), "expected the closing observation, got none");
    const bool refused = signal.final_position > 0;
    const double covered = refused ? 0 : signal.units + signal.final_position;
    require_count("settled fills", static_cast<int>(fills.size()), refused ? 1 : 2 + (covered > 0));
    const auto& seed = fills.front();
    seed.check_open(checks, 1, 60);
    checks.equal("first entry", seed.name, "L");
    checks.equal("long opened", seed.opened, 1.5);
    checks.equal("closed from flat", seed.closed, 0);

    before.check_stop(checks);
    // Rules 6:294–299 and 10:413–414. The sell puts the stop to sleep
    // at the call while the long is still held. Without a sell it works.
    require_count("working stops before the signal", before_call, 1);
    checks.equal("long held after the signal", held_after_call, 1.5);
    checks.equal("working stops after the signal", after_call, signal.type ? 0 : 1);
    // Rules 6:297 and 10:400–414. No look wakes the stop before the open.
    checks.equal("working stops before the opening match", at_open, signal.type ? 0 : 1);
    checks.equal("sell before signal", before.sells, 0);
    checks.equal("signal quote", signal_quote, 64);
    checks.equal("signal equity", signal_equity, 3060);
    checks.equal("opening quote", open_quote, signal.open);
    checks.equal("opening equity", open_equity, signal.open == 64 ? 3060 : 3067.5);
    if (signal.type) {
        require_count("pending reversal entries", opening.sells, 1);
        checks.equal("opposite market entry", opening.market_sell, true);
        checks.equal("side before reversal", opening.placement_side, static_cast<int>(PositionSide::LONG));
        checks.equal("attempted short", opening.opening_units, signal.units);
    } else {
        checks.equal("sell in stop control", opening.sells, 0);
        opening.check_stop(checks);
    }

    checks.equal("pending reversal after settlement", after->sells, 0);
    checks.equal("closing position", closing_units, signal.final_position);
    checks.equal("final position", physical_position().signed_units, signal.final_position);
    if (!refused) {
        const auto& exit = fills[1];
        checks.equal("long closed", exit.closed, 1.5);
        if (signal.type) {
            exit.check_open(checks, 4, signal.open);
            checks.equal("reversing order", exit.name, "R");
            checks.equal("short opened", exit.opened, -signal.units);
        } else {
            checks.equal("stop order", exit.name, "X");
            checks.equal("stop fill bar", exit.bar, 4);
            checks.equal("stop fill price", exit.price, 58);
        }
    }
    if (covered > 0) {
        const auto& call = fills.back();
        checks.equal("first margin order", call.name, "Margin call 0");
        checks.equal("margin bar", call.bar, 4);
        checks.equal("margin at open", call.at_open, false);
        checks.equal("margin price", call.price, 67);
        checks.equal("short covered", call.closed, covered);
        checks.equal("no long opened", call.opened, 0);
    }
    const auto lots = native_open_lots(64);
    require_count("remaining lots", static_cast<int>(lots.size()), signal.type ? 1 : 0);
    if (signal.type) {
        checks.equal("remaining entry", lots.front().entry_label, refused ? "L" : "R");
        checks.equal("remaining size", lots.front().signed_units, signal.final_position);
    }
}

int typed_turns() {
    // Rule 18 fixes the opening units at the signal. Rule 20 tests the gap.
    const Signal cases[] = {
        {"stop alone", std::nullopt, 0, 65, 50, 0, 0},
        {"fixed units", QtyType::FIXED, 7.5, 64, 50, 7.5, -7.5},
        {"cash refused on the gap", QtyType::CASH, 6200, 65, 50, 19, 1.5},
        {"cash at lower margin", QtyType::CASH, 6200, 65, 0.125, 19, -19},
        {"small share", QtyType::PERCENT_OF_EQUITY, 15, 64, 50, 1, -1},
        {"share at lower margin", QtyType::PERCENT_OF_EQUITY, 40, 64, 20, 3.5, -3.5},
        {"cash", QtyType::CASH, 2420, 64, 50, 7.5, -7.5},
        {"share", QtyType::PERCENT_OF_EQUITY, 40, 64, 50, 3.5, -3.5},
        {"share of marked equity", QtyType::PERCENT_OF_EQUITY, 42, 64, 50, 4, -4},
        // expectation corrected: -19 -> -11, because at 67 the requirement
        // is 19 × 67 × 5 / 2 = 3182.5 and equity is 3060 - 19 × 3 × 5 = 2775.
        // Rule 21 buys 4 × floor(407.5 / 167.5 / 0.5) half units, or 8.
        {"cash without a gap", QtyType::CASH, 6200, 64, 50, 19, -11},
    };
    int status = 0;
    for (const auto& signal : cases) {
        status = std::max(status, compare(signal.name, [&](Checks& checks) {
            const auto bar = [](int i, double open, double high, double low, double close) {
                return Bar{open, high, low, close, 240, 1767225600000LL + i * 60000LL};
            };
            const std::array<Bar, 6> tape{{
                bar(0, 60, 61, 59, 60), bar(1, 60, 61, 59, 60), bar(2, 60, 64, 59, 64),
                bar(3, 64, 65, 63, 64), bar(4, signal.open, 67, 56, 64), bar(5, 64, 65, 63, 64),
            }};
            TypedTurn host(signal);
            host.run(tape.data(), static_cast<int>(tape.size()), "1", "1");
            completed(host);
            host.check(checks);
        }));
    }
    return status;
}
} // namespace

int main() {
    return std::max({named_brackets(), targetless_guards(), global_limits(),
                     magnified_stop(), flat_stop(), market_brackets(), typed_turns()});
}
