#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();
constexpr double tick = 0.25;
constexpr double print = 47.25;
constexpr std::int64_t day = 86'400'000;
constexpr int placing = 2;
constexpr int later = 4;
using Bars = std::array<Bar, 6>;

Bars daily_bars() {
    Bars bars{};
    for (std::size_t i = 0; i < bars.size(); ++i) {
        const double price = i == placing ? print : print + tick * i;
        bars[i] = {price, price + 0.5, price - 0.5, price, 37,
                   (713 + static_cast<std::int64_t>(i)) * day};
    }
    return bars;
}

struct Settings {
    int cap;
    int slip;
    double fee;
};
struct Fill {
    std::string id;
    int bar;
    std::int64_t time;
    double price;
    double units;
};
struct Expected {
    const char* id;
    double signed_units;
    bool limit = false;
    int bar = placing;
    bool at_open = false;
};
struct TradeRow {
    const char* entry;
    const char* exit;
    int entered;
    int exited;
    double signed_units;
};

class Host final : public source::PineStrategyHost {
public:
    using Calls = std::function<void(Host&)>;

    Host(Settings settings, int held, bool recalculate, bool flatten, const Calls& calls)
        : held_(held), flatten_(flatten), calls_(calls) {
        source::PineStrategyConfig config;
        config.process_orders_on_close = true;
        config.calc_on_order_fills = recalculate;
        config.pyramiding = settings.cap;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1;
        config.margin_long = config.margin_short = 100;
        config.initial_capital = 74'000;
        config.slippage = settings.slip;
        config.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        config.commission_value = settings.fee;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(tick);
        set_syminfo_pointvalue(1);
    }

    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (!is_last_tick_ || bar < 0 || bar >= static_cast<int>(times.size()) || times[bar]) return;
        const auto point = current_execution_point();
        if (!point) return;
        times[bar] = point->decision.coordinate.effective_time_ms;
        if (bar == 0 && held_) strategy_entry("held", held_ > 0, missing, missing, 1);
        if (bar == placing) {
            before = physical_position().signed_units;
            calls_(*this);
        }
        if (bar == later && flatten_) strategy_close_all();
    }

    std::array<std::int64_t, 6> times{};
    double before = missing;
    std::vector<Fill> fills;

private:
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& event,
                                 const NativeDecisionContext&) override {
        const auto& id = event.request().label;
        if (id == "held" && event.interval_index() == 0) return;
        fills.push_back({id, event.interval_index(), event.effective_time_ms(), event.resolved_price,
                         event.closed_units + std::abs(event.opened_units)});
    }

    int held_;
    bool flatten_;
    const Calls& calls_;
};

bool check(Settings settings, const std::string& name, int held, const Host::Calls& calls,
           const std::vector<Expected>& expected, const std::vector<TradeRow>& trades = {},
           bool recalculate = false, const Bars& bars = daily_bars()) {
    Host host(settings, held, recalculate, !trades.empty(), calls);
    host.run(bars.data(), static_cast<int>(bars.size()), "1D", "1D", false);
    const auto describe = [&] {
        std::cerr << name << " held=" << held << " cap=" << settings.cap << " slip="
                  << settings.slip << " fee=" << settings.fee << " recalculate=" << recalculate;
    };
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.before != held
        || !host.times[placing] || host.fills.size() != expected.size()
        || (!trades.empty() && host.closed_trade_count() != trades.size())) {
        describe();
        std::cerr << " NOT COMPARED: status " << host.last_run_status() << " expected 0; error '"
                  << host.last_error() << "' expected ''; held " << host.before << " expected "
                  << held << "; close time " << host.times[placing] << " expected positive; fills "
                  << host.fills.size() << " expected " << expected.size();
        if (!trades.empty())
            std::cerr << "; trades " << host.closed_trade_count() << " expected " << trades.size();
        std::cerr << '\n';
        return false;
    }
    double position = held;
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& want = expected[i];
        const auto& got = host.fills[i];
        const auto& bar = bars[want.bar];
        const auto time = want.at_open ? bar.timestamp : host.times[want.bar];
        const double price = (want.at_open ? bar.open : bar.close)
            + (want.limit ? 0.0 : std::copysign(settings.slip * tick, want.signed_units));
        position += want.signed_units;
        if (got.id != want.id || got.bar != want.bar || got.time != time
            || got.price != price || got.units != std::abs(want.signed_units)) {
            describe();
            std::cerr << " FAIL: fill " << i << " (id, bar, time, price, units) "
                      << got.id << ' ' << got.bar << ' ' << got.time << ' ' << got.price << ' '
                      << got.units << " expected " << want.id << ' ' << want.bar << ' ' << time
                      << ' ' << price << ' ' << std::abs(want.signed_units) << '\n';
            return false;
        }
    }
    for (std::size_t i = 0; i < trades.size(); ++i) {
        const auto got = host.get_trade(static_cast<int>(i));
        const auto& want = trades[i];
        const double units = got.is_long ? got.qty : -got.qty;
        // TradingView reading READ-running-1215: a close shows profits so
        // far less the entry fees that lots still open have already paid.
        // If the addition filled first, subtract its one fee from the
        // first profit. If the exit filled first, subtract zero.
        const double paid = host.fills.front().id == "add" ? settings.fee : 0.0;
        if (i == 0 && got.exit_id == "X" && got.cumulative_pnl != got.pnl - paid) {
            describe();
            std::cerr << " FAIL: closing balance " << got.cumulative_pnl
                      << " expected " << got.pnl - paid << '\n';
            return false;
        }
        if (got.open_at_end || got.entry_id != want.entry || got.exit_id != want.exit
            || got.entry_bar_index != want.entered || got.exit_bar_index != want.exited
            || units != want.signed_units) {
            describe();
            std::cerr << " FAIL: trade " << i << ' ' << got.entry_id << ':' << got.entry_bar_index
                      << '/' << got.exit_id << ':' << got.exit_bar_index << ' ' << units
                      << " expected " << want.entry << ':' << want.entered << '/' << want.exit
                      << ':' << want.exited << ' ' << want.signed_units << '\n';
            return false;
        }
    }
    const auto after = host.physical_position().signed_units;
    if (after != position) {
        describe();
        std::cerr << " FAIL: position " << after << " expected " << position << '\n';
        return false;
    }
    return true;
}

// TradingView reading READ-running-1215: a closed row shows the account's
// result at its close, before the next opening pays its fee.
// A held long of 1 bought at 100 closes at 104 while a new
// long and a short turn the book on the same bar; every order pays a fee
// of 1. Submit the sell first. The buy fills before both sells, which keep
// queue order, so the first close still owes the new long's paid entry
// fee: its profit is 4 - 2 = 2 and its balance 2 - 1 = 1. The turn closes
// that long at no move with half of its fee: -1 - 0.5 = -1.5, balance
// 2 - 1.5 = 0.5, the new short's half not deducted. The short gains
// 104 - 98 = 6 less 0.5 + 1 in fees, 4.5, so the balance ends at 5.
bool balance_through_turn() {
    const Host::Calls calls = [](Host& s) {
        s.strategy_close("held");
        s.strategy_entry("reopen", true, missing, missing, 1);
        s.strategy_entry("turn", false, missing, missing, 1);
    };
    Host host({3, 0, 1}, 1, false, true, calls);
    host.set_syminfo_mintick(0.01);
    auto bars = daily_bars();
    for (int i = 0; i < static_cast<int>(bars.size()); ++i) {
        const double price = i < placing ? 100 : i == placing ? 104 : 98;
        bars[i] = {price, price, price, price, 37, bars[i].timestamp};
    }
    host.run(bars.data(), static_cast<int>(bars.size()), "1D", "1D", false);
    if (!host.last_error().empty() || host.closed_trade_count() != 3) {
        std::cerr << "NOT COMPARED: balance through turn expected 3 trades, got "
                  << host.closed_trade_count() << ' ' << host.last_error() << '\n';
        return false;
    }
    const auto first = host.get_trade(0), second = host.get_trade(1), third = host.get_trade(2);
    if (first.entry_id == "held" && second.entry_id == "reopen" && third.entry_id == "turn"
        && first.exit_time == second.exit_time && second.closes_before_entry == 0
        && third.closes_before_entry == 2 && float(first.cumulative_pnl) == 1.0f
        && float(second.cumulative_pnl) == 0.5f && float(third.cumulative_pnl) == 5.0f)
        return true;
    std::cerr << "FAIL: expected closing balances 1 0.5 5, got "
              << first.cumulative_pnl << ' ' << second.cumulative_pnl << ' '
              << third.cumulative_pnl << '\n';
    return false;
}

enum class Kind { Market, Stop, Limit };
struct Leg {
    const char* id;
    int side;
    Kind kind;
};
struct Pair {
    const char* name;
    bool entry;
    Leg first;
    Leg second;
};

// Written in fill order. Each pair is submitted in both directions.
constexpr Pair pairs[] = {
    // Measured on TradingView (2026-12-12): opposite market entries, buy first.
    {"market entries", true, {"B", 1, Kind::Market}, {"S", -1, Kind::Market}},
    // Measured on TradingView (2026-12-12): opposite market orders, buy first.
    {"market orders", false, {"B", 1, Kind::Market}, {"S", -1, Kind::Market}},
    // Measured on TradingView (2026-12-12): buy market before sell stop.
    {"buy market, sell stop", false, {"B", 1, Kind::Market}, {"S", -1, Kind::Stop}},
    // Measured on TradingView (2026-12-12): buy stop before sell market.
    {"buy stop, sell market", false, {"B", 1, Kind::Stop}, {"S", -1, Kind::Market}},
    // Measured on TradingView (2026-12-12): buy market before sell limit.
    {"buy market, sell limit", false, {"B", 1, Kind::Market}, {"S", -1, Kind::Limit}},
    // Measured on TradingView (2026-12-12): sell market before buy limit.
    {"sell market, buy limit", false, {"S", -1, Kind::Market}, {"B", 1, Kind::Limit}},
    // Measured on TradingView (2026-12-12): buy stop before sell stop.
    {"opposite stops", true, {"B", 1, Kind::Stop}, {"S", -1, Kind::Stop}},
    // Measured on TradingView (2026-12-12): buy stop before sell limit.
    {"buy stop, sell limit", true, {"B", 1, Kind::Stop}, {"S", -1, Kind::Limit}},
    // Measured on TradingView (2026-12-12): sell stop before buy limit.
    {"sell stop, buy limit", true, {"S", -1, Kind::Stop}, {"B", 1, Kind::Limit}},
    // Measured on TradingView (2026-12-12): buy limit before sell limit.
    {"opposite limits", true, {"B", 1, Kind::Limit}, {"S", -1, Kind::Limit}},
    // Measured on TradingView (2026-12-12): buy stop before buy limit.
    {"buy stop and limit", true, {"stop", 1, Kind::Stop}, {"limit", 1, Kind::Limit}},
    // Measured on TradingView (2026-12-12): sell stop before sell limit.
    {"sell stop and limit", true, {"stop", -1, Kind::Stop}, {"limit", -1, Kind::Limit}},
};

bool pair_at_close(Settings settings, const Pair& pair, int held, bool backwards) {
    const auto& earlier = backwards ? pair.second : pair.first;
    const auto& later_call = backwards ? pair.first : pair.second;
    const auto place = [&](Host& host, const Leg& leg) {
        const double limit = leg.kind == Kind::Limit ? print + leg.side : missing;
        const double stop = leg.kind == Kind::Stop ? print - leg.side : missing;
        if (pair.entry) host.strategy_entry(leg.id, leg.side > 0, limit, stop, 1);
        else host.strategy_order(leg.id, leg.side > 0, 1, limit, stop);
    };
    // Only a market call changes the book seen by the next call. Raw
    // orders supply their whole count, including any units they close.
    const auto size = [&](const Leg& leg, double book) {
        return leg.side - (pair.entry && book * leg.side < 0 ? book : 0.0);
    };
    const double first = size(earlier, held);
    const double second = size(later_call, earlier.kind == Kind::Market ? held + first : held);
    return check(settings, std::string(pair.name) + " first call " + earlier.id, held,
        [&](Host& host) {
            place(host, earlier);
            place(host, later_call);
        }, {{pair.first.id, backwards ? second : first, pair.first.kind == Kind::Limit},
            {pair.second.id, backwards ? first : second, pair.second.kind == Kind::Limit}});
}

// Derived, not measured: three entries share the print; tied stops keep call order.
bool three_entries(Settings settings, int held, bool backwards) {
    const char* first = backwards ? "late" : "early";
    const char* second = backwards ? "early" : "late";
    const double buy = held < 0 ? 2 : 1;
    const double sell = held > 0 ? -2 : -1;
    return check(settings, std::string("three entries, first stop ") + first, held, [&](Host& s) {
        if (!backwards) s.strategy_entry("sell", false, print - 1, missing, 1);
        s.strategy_entry(first, true, missing, print - 1, 1);
        s.strategy_entry(second, true, missing, print - 1, 1);
        if (backwards) s.strategy_entry("sell", false, print - 1, missing, 1);
    }, {{first, buy}, {second, buy}, {"sell", sell, true}});
}

// Derived, not measured: a raw buy and an entry sell limit have one fill point.
bool mixed_calls(Settings settings, bool backwards) {
    return check(settings, backwards ? "entry then order" : "order then entry", 0, [&](Host& s) {
        if (!backwards) s.strategy_order("buy", true, 1);
        s.strategy_entry("sell", false, print - 1, missing, 1);
        if (backwards) s.strategy_order("buy", true, 1);
    }, {{"buy", 1}, {"sell", backwards ? -1.0 : -2.0, true}});
}

// Derived, not measured: the stop that is harder to reach fills first, although
// it was called last. TradingView showed that order for two stops closing a
// position, in both call orders (measured 2026-12-12).
bool different_stops(Settings settings) {
    return check(settings, "harder stop first", 0, [](Host& s) {
        s.strategy_entry("easier", true, missing, print - 1, 1);
        s.strategy_entry("harder", true, missing, print - tick, 1);
    }, {{"harder", 1}, {"easier", 1}});
}

// Derived, not measured: the close arms only the stop. The next open
// reaches the limit without crossing the stop again.
bool armed_at_close(Settings settings, int side, int held) {
    auto bars = daily_bars();
    constexpr int next = placing + 1;
    const double gap = print - 4 * side;
    bars[next] = {gap, gap + 0.5, gap - 0.5, gap, 41, bars[next].timestamp};
    return check(settings, side > 0 ? "armed buy" : "armed sell", held, [&](Host& s) {
        s.strategy_entry("turn", side > 0, print - 2 * side, print - side, 1);
    }, {{"turn", static_cast<double>(side - held), true, next, true}}, {}, false, bars);
}

// Derived, not measured: the market close takes only the held lot.
// One or both waiting limits open new lots at the same print.
bool adds_after_flatten(Settings settings, int count, bool raw_second) {
    std::vector<Expected> fills{{"__close__", -1}, {"first", 1, true}};
    std::vector<TradeRow> trades{{"held", "__close__", 0, placing, 1},
                                 {"first", "__close__", placing, later, 1}};
    if (count == 2) {
        fills.push_back({"second", 1, true});
        trades.push_back({"second", "__close__", placing, later, 1});
    }
    fills.push_back({"__close__", -static_cast<double>(count), false, later});
    const char* name = count == 1 ? "one addition" :
        (raw_second ? "entry and order additions" : "two entry additions");
    return check(settings, name, 1, [&](Host& s) {
        s.strategy_entry("first", true, print + 1, missing, 1);
        if (count == 2) {
            if (raw_second) s.strategy_order("second", true, 1, print + 1);
            else s.strategy_entry("second", true, print + 1, missing, 1);
        }
        s.strategy_close_all();
    }, fills, trades);
}

// Derived, not measured: the close_all called first leaves nothing held, so
// the one slot is free for the entry. Both are market orders at this print:
// the buy fills first, and two orders of one side keep their call order.
bool entry_after_flatten(Settings settings, int held, int side) {
    const Expected close{"__close__", -static_cast<double>(held)};
    const Expected entry{"again", static_cast<double>(side)};
    const bool entry_first = side > 0 && held > 0;
    return check({1, settings.slip, settings.fee},
        side == held ? "same side after close_all" : "other side after close_all", held, [&](Host& s) {
            s.strategy_close_all();
            s.strategy_entry("again", side > 0, missing, missing, 1);
        }, {entry_first ? entry : close, entry_first ? close : entry,
            {"__close__", -static_cast<double>(side), false, later}},
        {{"held", "__close__", 0, placing, static_cast<double>(held)},
         {"again", "__close__", placing, later, static_cast<double>(side)}});
}

// Derived, not measured: an exit of the held trade beside an entry that adds to
// it, both reached by this print. TradingView showed the order for entries and
// plain orders at a close (measured 2026-12-12): market orders and stops first,
// the buys before the sells, then the limits, the buys before the sells. An
// exit's stop or limit takes the same place.
bool exit_beside_add(Settings settings, int held, Kind exit, Kind add, bool named, bool exit_first) {
    const auto rank = [](int side, Kind kind) {
        return (kind == Kind::Limit ? 2 : 0) + (side < 0 ? 1 : 0);
    };
    const char* kinds[] = {"market", "stop", "limit"};
    const Expected closing{"X", -static_cast<double>(held), exit == Kind::Limit};
    const Expected opening{"add", static_cast<double>(held), add == Kind::Limit};
    const bool closes_first = rank(-held, exit) < rank(held, add);
    const std::string name = std::string(named ? "" : "unnamed ") + kinds[static_cast<int>(exit)]
        + " exit beside " + kinds[static_cast<int>(add)] + " entry, first call "
        + (exit_first ? "X" : "add");
    return check(settings, name, held, [&](Host& s) {
        const auto leave = [&] {
            s.strategy_exit("X", named ? "held" : "", exit == Kind::Limit ? print - held : missing,
                            exit == Kind::Stop ? print + held : missing);
        };
        if (exit_first) leave();
        s.strategy_entry("add", held > 0, add == Kind::Limit ? print + held : missing,
                         add == Kind::Stop ? print - held : missing, 1);
        if (!exit_first) leave();
    }, {closes_first ? closing : opening, closes_first ? opening : closing,
        {"__close__", -static_cast<double>(held), false, later}},
       {{"held", "X", 0, placing, static_cast<double>(held)},
        {"add", "__close__", placing, later, static_cast<double>(held)}});
}

// Derived, not measured: a named close fills before the sell stop or limit.
// Only a close called first reduces the size of the reversing entry.
bool reversal(Settings settings, Kind kind, bool close_first, bool recalculate) {
    const double size = close_first ? 1 : 2;
    const bool limit = kind == Kind::Limit;
    const std::string name = std::string(close_first ? "close first, " : "entry first, ")
        + (limit ? "sell limit" : "sell stop");
    return check(settings, name, 1, [&](Host& s) {
        if (close_first) s.strategy_close("held");
        s.strategy_entry("turn", false, limit ? print - 1 : missing, limit ? missing : print + 1, 1);
        if (!close_first) s.strategy_close("held");
    }, {{"__close__held", -1}, {"turn", -size, limit}, {"__close__", size, false, later}},
       {{"held", "__close__held", 0, placing, 1}, {"turn", "__close__", placing, later, -size}},
       recalculate);
}
} // namespace

int main() {
    int failures = !balance_through_turn();
    // Derived, not measured: the same rank with room for additions,
    // with one tick of slippage, and with a fee per order.
    constexpr Settings runs[] = {{3, 0, 0}, {3, 1, 0}, {3, 0, 0.5}};
    for (const auto settings : runs) {
        for (bool backwards : {false, true}) {
            for (int held : {0, 1, -1}) {
                for (const auto& pair : pairs)
                    failures += !pair_at_close(settings, pair, held, backwards);
                failures += !three_entries(settings, held, backwards);
            }
            failures += !mixed_calls(settings, backwards);
        }
        failures += !different_stops(settings);
        for (int side : {1, -1}) {
            failures += !armed_at_close(settings, side, 0);
            failures += !armed_at_close(settings, side, -side);
        }
        failures += !adds_after_flatten(settings, 1, false);
        failures += !adds_after_flatten(settings, 2, false);
        failures += !adds_after_flatten(settings, 2, true);
        for (int held : {1, -1})
            for (int side : {1, -1}) failures += !entry_after_flatten(settings, held, side);
        for (bool exit_first : {false, true}) {
            for (int held : {1, -1}) {
                for (Kind exit : {Kind::Stop, Kind::Limit})
                    for (Kind add : {Kind::Market, Kind::Stop, Kind::Limit})
                        failures += !exit_beside_add(settings, held, exit, add, true, exit_first);
                // The whole position is closed before the limit entry opens, so
                // an exit without an entry name takes the held trade alone.
                failures += !exit_beside_add(settings, held, Kind::Stop, Kind::Limit, false, exit_first);
            }
        }
        for (Kind kind : {Kind::Stop, Kind::Limit})
            for (bool close_first : {false, true})
                for (bool recalculate : {false, true})
                    failures += !reversal(settings, kind, close_first, recalculate);
    }
    return failures != 0;
}
