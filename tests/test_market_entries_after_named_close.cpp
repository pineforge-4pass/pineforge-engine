#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <exception>
#include <iostream>
#include <limits>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
constexpr double omitted = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 1704067200000LL;
constexpr std::int64_t quarter_hour = 900000;
constexpr int bar_count = 8;

struct Case {
    const char* name;
    bool seed_long;
    const char* first;
    const char* second;
    double seed_qty;
    double default_qty;
    double second_qty;
    bool two_slots;
    bool cancel_first;
};

struct Fill {
    std::string id;
    std::string comment;
    std::int64_t time;
    double opened;
    double closed;
};

class Book final : public source::PineStrategyHost {
public:
    explicit Book(const Case& c) : c(c) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.pyramiding = c.two_slots ? 2 : 1;
        config.default_qty_value = c.default_qty;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.01);
        set_syminfo_metadata("qty_step", 0.001);
        fixture_retain_all_events();
    }

    void on_source_bar(const Bar& bar) override {
        ++callbacks;
        const int i = pine_bar_index();
        if (i == 0) strategy_entry("base", c.seed_long, omitted, omitted, c.seed_qty);
        if (i == 2) {
            seed = native_open_lots(bar.close);
            strategy_close("base", "c1", omitted, omitted, false, 1);
            strategy_entry(c.first, !c.seed_long);
            // A single close followed by two entries with room for both;
            // a rule that simply deletes other IDs behind a close is wrong.
            if (!c.two_slots)
                strategy_close("base", "c2", omitted, omitted, false, 2);
            if (c.cancel_first) strategy_cancel(c.first);
            strategy_entry(c.second, !c.seed_long, omitted, omitted, c.second_qty);
        }
        if (i == 3) {
            after = native_open_lots(bar.close);
            pending_after = pending_order_count();
            if (c.two_slots) strategy_close_all();
            else {
                strategy_close(c.first, "", omitted, omitted, false, 3);
                strategy_close(c.second, "", omitted, omitted, false, 4);
            }
        }
        if (!c.two_slots && i == 4) strategy_close_all();
    }

    const Case& c;
    int callbacks = 0;
    int pending_after = -1;
    std::vector<NativeOpenLot> seed, after;
};

template<class Actual, class Expected>
bool check_value(const std::string& where, const Actual& actual, const Expected& expected) {
    if (actual == expected) return true;
    std::cerr << "FAIL " << where << ": expected " << expected << ", got " << actual << '\n';
    return false;
}

int run(const Case& c) {
    std::array<Bar, bar_count> bars{};
    for (int i = 0; i < bar_count; ++i) {
        const double p = 100.0 + i;
        bars[i] = {p, p + 2, p - 1, p + 1, 1000, start + i * quarter_hour};
    }
    Book book(c);
    book.run(bars.data(), bar_count, "15", "15", false);
    const double sign = c.seed_long ? 1.0 : -1.0;
    const double seed_qty = std::isnan(c.seed_qty) ? c.default_qty : c.seed_qty;
    if (!book.last_error().empty() || book.callbacks != bar_count || book.seed.size() != 1 ||
        book.seed.front().entry_label != "base" || book.seed.front().signed_units != sign * seed_qty) {
        std::cerr << "NOT COMPARED " << c.name << ": expected " << bar_count
                  << " callbacks and base lot " << sign * seed_qty << "; got "
                  << book.callbacks << " callbacks, " << book.seed.size()
                  << " seed lots";
        for (const auto& lot : book.seed)
            std::cerr << " [" << lot.entry_label << ": " << lot.signed_units << ']';
        std::cerr << ", run error '" << book.last_error() << "'\n";
        return 2;
    }

    // Check quantities and ownership at the fill, before the cleanup close can
    // hide an extra entry. The fill stream distinguishes c1 from c2 even if
    // they have the same label and the two trades end at the same net size.
    const std::string label = std::string(c.name) + ": ";
    const auto first_time = bars[3].timestamp;
    const auto exit_time = first_time + quarter_hour;
    const double second_qty = std::isnan(c.second_qty) ? c.default_qty : c.second_qty;
    const char* survivor = c.cancel_first ? c.second : c.first;
    // TradingView, recorded 2026-12-13 with a script that makes the same calls
    // with the same sizes, on both sides (the released-slot case):
    // expectation corrected: 4.5 -> 7.5, because cancellation restores the seed
    // before sizing the next order, and the close still fills first.
    const double survivor_qty = c.cancel_first ? seed_qty + second_qty : c.default_qty;
    const std::string close_id = c.two_slots ? "__close__" : "__close__" + std::string(survivor);
    std::vector<Fill> fills;
    int second_fills = 0;
    for (const auto& event : book.native_events(0)) {
        if (!event.command) continue;
        const auto* e = std::get_if<native_order::ExecutionAppliedEvent>(&*event.command);
        if (!e) continue;
        fills.push_back({e->request().label, e->request().comment, e->interval_open_ms(),
                         e->opened_units, e->closed_units});
        if (e->request().label == c.second) ++second_fills;
    }
    bool ok = check_value(label + c.second + " entry fills", second_fills,
                          c.two_slots || c.cancel_first ? 1 : 0);
    ok &= check_value(label + "working orders after fills", book.pending_after, 0);
    ok &= check_value(label + "open lots after fills", book.after.size(), c.two_slots ? 2U : 1U);
    if (!book.after.empty()) {
        ok &= check_value(label + "first lot ID", book.after[0].entry_label, survivor);
        ok &= check_value(label + "first lot units", book.after[0].signed_units, -sign * survivor_qty);
    }
    if (c.two_slots && book.after.size() >= 2) {
        ok &= check_value(label + "second lot ID", book.after[1].entry_label, c.second);
        ok &= check_value(label + "second lot units", book.after[1].signed_units, -sign * second_qty);
    }

    std::vector<Fill> wanted{
        {"base", "", bars[1].timestamp, sign * seed_qty, 0},
        {"__close__base", "c1", bars[3].timestamp, 0, seed_qty},
        {survivor, "", first_time, -sign * survivor_qty, 0},
    };
    if (c.two_slots)
        wanted.push_back({c.second, "", first_time, -sign * second_qty, 0});
    wanted.push_back({close_id, "", exit_time, 0, survivor_qty + (c.two_slots ? second_qty : 0)});
    ok &= check_value(label + "applied fills", fills.size(), wanted.size());
    for (std::size_t i = 0; i < fills.size(); ++i) {
        const auto& f = fills[i];
        std::cout << label << "fill " << i << ' ' << f.time << ' ' << f.id << " ["
                  << f.comment << "] opened=" << f.opened << " closed=" << f.closed << '\n';
        if (i >= wanted.size()) continue;
        const auto& w = wanted[i];
        const auto prefix = label + "fill " + std::to_string(i) + " ";
        ok &= check_value(prefix + "ID", f.id, w.id);
        if (w.id == "__close__base") ok &= check_value(prefix + "comment", f.comment, w.comment);
        ok &= check_value(prefix + "epoch", f.time, w.time);
        ok &= check_value(prefix + "opened", f.opened, w.opened);
        ok &= check_value(prefix + "closed", f.closed, w.closed);
    }
    ok &= check_value(label + "closed trades", book.closed_trade_count(), c.two_slots ? 3U : 2U);
    for (int i = 0; i < book.trade_count(); ++i) {
        const auto t = book.get_trade(i);
        const auto prefix = label + "trade " + std::to_string(i) + " ";
        const bool base = i == 0;
        ok &= check_value(prefix + "entry ID", t.entry_id, base ? "base" : i == 1 ? survivor : c.second);
        ok &= check_value(prefix + "exit ID", t.exit_id, base ? "__close__base" : close_id);
        ok &= check_value(prefix + "side", t.is_long, base ? c.seed_long : !c.seed_long);
        ok &= check_value(prefix + "quantity", t.qty, base ? seed_qty : i == 1 ? survivor_qty : second_qty);
        ok &= check_value(prefix + "entry epoch", t.entry_time, base ? bars[1].timestamp : first_time);
        ok &= check_value(prefix + "exit epoch", t.exit_time, base ? bars[3].timestamp : exit_time);
    }
    ok &= check_value(label + "final position", book.physical_position().signed_units, 0.0);
    ok &= check_value(label + "final working requests",
                      static_cast<std::size_t>(book.pending_order_count()), 0U);
    return ok ? 0 : 1;
}

struct MeasuredTurn {
    const char* name;
    bool held_long;
    bool two_calls;
    double fixed_units = 1.0;
    const char* opposite_id() const { return held_long ? "S" : "L"; }
};

class MeasuredBook final : public source::PineStrategyHost {
public:
    explicit MeasuredBook(MeasuredTurn row) : row(row) {
        source::PineStrategyConfig config;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = row.fixed_units;
        config.pyramiding = 2;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.margin_long = 100;
        config.margin_short = 100;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    void on_source_bar(const Bar& bar) override {
        switch (pine_bar_index()) {
        case 0: strategy_entry("A", row.held_long); break;
        case 1: strategy_entry("B", row.held_long); break;
        case 2:
            before = native_open_lots(bar.close);
            strategy_close("A");
            strategy_entry(row.opposite_id(), !row.held_long);
            if (row.two_calls) strategy_entry(row.opposite_id(), !row.held_long);
            break;
        case 3:
            after = live_position_size();
            strategy_close_all();
            break;
        }
    }

    MeasuredTurn row;
    std::vector<NativeOpenLot> before;
    double after = omitted;
};

int run_measured(MeasuredTurn row) {
    const Bar bars[] = {
        {100, 101, 99, 100, 1000, start},
        {101, 102, 100, 101, 1000, start + quarter_hour},
        {102, 103, 101, 102, 1000, start + 2 * quarter_hour},
        {103, 104, 102, 103, 1000, start + 3 * quarter_hour},
        {104, 105, 103, 104, 1000, start + 4 * quarter_hour},
    };
    MeasuredBook book(row);
    book.run(bars, 5, "15", "15", false);
    const double held_per_lot = row.held_long ? row.fixed_units : -row.fixed_units;
    if (!book.last_error().empty() || book.before.size() != 2
        || book.before[0].entry_label != "A" || book.before[0].signed_units != held_per_lot
        || book.before[1].entry_label != "B" || book.before[1].signed_units != held_per_lot) {
        std::cerr << "NOT COMPARED " << row.name << ": expected A=" << held_per_lot
                  << ", B=" << held_per_lot << "; got " << book.before.size() << " lots";
        for (const auto& lot : book.before) std::cerr << ' ' << lot.entry_label << '=' << lot.signed_units;
        std::cerr << ", error '" << book.last_error() << "'\n";
        return 2;
    }
    const std::string where = std::string(row.name) + ": ";
    if (!std::isfinite(book.after)) {
        std::cerr << "NOT COMPARED " << where << "expected a position on bar 3, got "
                  << book.after << '\n';
        return 2;
    }
    const double expected_after = row.two_calls ? 0.0 : -held_per_lot;
    bool ok = check_value(where + "position after tested open", book.after, expected_after);
    ok &= check_value(where + "position after final close", book.live_position_size(), 0.0);
    const std::size_t expected_trades = row.two_calls ? 2U : 3U;
    if (!check_value(where + "closed trades", book.closed_trade_count(), expected_trades)) {
        std::cerr << "NOT COMPARED " << where << "trade fields; expected " << expected_trades
                  << " closed trades, got " << book.closed_trade_count() << '\n';
        return 1;
    }
    const auto trade = [&](int i, const char* entry, const char* exit, bool is_long,
                           int entry_bar, int exit_bar) {
        const auto t = book.get_trade(i);
        const auto label = where + "trade " + std::to_string(i + 1) + " ";
        ok &= check_value(label + "entry ID", t.entry_id, entry);
        ok &= check_value(label + "exit ID", t.exit_id, exit);
        ok &= check_value(label + "side", t.is_long, is_long);
        ok &= check_value(label + "units", t.qty, row.fixed_units);
        ok &= check_value(label + "entry bar", t.entry_bar_index, entry_bar);
        ok &= check_value(label + "exit bar", t.exit_bar_index, exit_bar);
        ok &= check_value(label + "entry price", t.entry_price, bars[entry_bar].open);
        ok &= check_value(label + "exit price", t.exit_price, bars[exit_bar].open);
    };
    trade(0, "A", "__close__A", row.held_long, 1, 3);
    trade(1, "B", row.opposite_id(), row.held_long, 2, 3);
    if (!row.two_calls) trade(2, row.opposite_id(), "__close__", !row.held_long, 3, 4);
    std::cout << (ok ? "PASS " : "FAIL ") << row.name << '\n';
    return ok ? 0 : 1;
}

enum class ExitPath {
    both_on_bar_three,
    limit_then_stop,
    stop_then_cleanup,
};

struct PartialExitRow {
    const char* name;
    bool held_long;
    double offset;
    ExitPath path;

    const char* turn_id() const { return held_long ? "S" : "L"; }
    double limit_level(double close) const {
        return close + (held_long ? -offset : offset);
    }
    double stop_level(double close) const {
        return close + (held_long ? offset : -offset);
    }
};

class PartialExitBook final : public source::PineStrategyHost {
public:
    explicit PartialExitBook(PartialExitRow row) : row(row) {
        source::PineStrategyConfig config;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 2;
        config.process_orders_on_close = false;
        config.calc_on_order_fills = false;
        config.margin_long = 100;
        config.margin_short = 100;
        configure_pine_strategy(config);
        set_syminfo_mintick(0.01);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }

    void on_source_bar(const Bar& bar) override {
        ++callbacks;
        switch (pine_bar_index()) {
        case 0:
            strategy_entry("A", row.held_long);
            break;
        case 1:
            strategy_entry("B", row.held_long);
            break;
        case 2:
            before = native_open_lots(bar.close);
            strategy_close("A");
            strategy_entry(row.turn_id(), !row.held_long);
            strategy_exit("LIM", row.turn_id(), row.limit_level(bar.close), omitted,
                          omitted, omitted, omitted, 100.0, {}, 0.5);
            strategy_exit("STP", row.turn_id(), omitted, row.stop_level(bar.close),
                          omitted, omitted, omitted, 100.0, {}, 0.5);
            break;
        case 3:
            positions[3] = live_position_size();
            break;
        case 4:
            positions[4] = live_position_size();
            break;
        case 5:
            positions[5] = live_position_size();
            strategy_close_all();
            break;
        case 6:
            positions[6] = live_position_size();
            break;
        default:
            break;
        }
    }

    PartialExitRow row;
    int callbacks = 0;
    std::vector<NativeOpenLot> before;
    std::array<double, 7> positions{};
};

int run_partial_exits(PartialExitRow row) {
    std::array<Bar, 7> bars{};
    for (int i = 0; i < 7; ++i)
        bars[i] = {100, 101, 99, 100, 1000, start + i * quarter_hour};
    const double close = bars[2].close;
    const double limit = row.limit_level(close);
    const double stop = row.stop_level(close);
    const double upper = close + row.offset;
    const double lower = close - row.offset;
    const auto make_bar = [&](int i, double high, double low) {
        return Bar{close, high, low, close, 1000, start + i * quarter_hour};
    };

    switch (row.path) {
    case ExitPath::both_on_bar_three:
        bars[3] = make_bar(3, upper + 0.10, lower - 0.10);
        break;
    case ExitPath::limit_then_stop:
        if (row.held_long) {
            bars[3] = make_bar(3, stop - 0.02, limit - 0.10);
            bars[4] = make_bar(4, stop + 0.10, limit + 0.02);
        } else {
            bars[3] = make_bar(3, limit + 0.10, stop + 0.02);
            bars[4] = make_bar(4, limit - 0.02, stop - 0.10);
        }
        break;
    case ExitPath::stop_then_cleanup:
        bars[3] = make_bar(3, upper - 0.02, lower + 0.02);
        if (row.held_long)
            bars[4] = make_bar(4, stop + 0.10, limit + 0.02);
        else
            bars[4] = make_bar(4, limit - 0.02, stop - 0.10);
        break;
    }
    bars[5] = make_bar(5, upper - 0.02, lower + 0.02);
    bars[6] = make_bar(6, upper - 0.02, lower + 0.02);

    PartialExitBook book(row);
    book.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    const double held_sign = row.held_long ? 1.0 : -1.0;
    if (!book.last_error().empty() || book.callbacks != 7 || book.before.size() != 2
        || book.before[0].entry_label != "A"
        || book.before[0].signed_units != held_sign
        || book.before[1].entry_label != "B"
        || book.before[1].signed_units != held_sign) {
        std::cerr << "NOT COMPARED " << row.name << ": expected A=" << held_sign
                  << ", B=" << held_sign << "; got " << book.before.size() << " lots";
        for (const auto& lot : book.before)
            std::cerr << ' ' << lot.entry_label << '=' << lot.signed_units;
        std::cerr << ", callbacks " << book.callbacks << ", error '"
                  << book.last_error() << "'\n";
        return 2;
    }

    const std::string where = std::string(row.name) + ": ";
    bool ok = true;
    const auto check_trade = [&](const auto& trade, const std::string& label,
                                 const char* entry, const char* exit, bool is_long,
                                 int entry_bar, int exit_bar, double qty,
                                 double exit_price) {
        bool result = true;
        result &= check_value(label + "entry ID", trade.entry_id, entry);
        result &= check_value(label + "exit ID", trade.exit_id, exit);
        result &= check_value(label + "side", trade.is_long, is_long);
        result &= check_value(label + "quantity", trade.qty, qty);
        result &= check_value(label + "entry bar", trade.entry_bar_index, entry_bar);
        result &= check_value(label + "exit bar", trade.exit_bar_index, exit_bar);
        result &= check_value(label + "entry price", trade.entry_price,
                              bars[entry_bar].open);
        result &= check_value(label + "exit price", trade.exit_price, exit_price);
        result &= check_value(label + "entry time", trade.entry_time,
                              bars[entry_bar].timestamp);
        result &= check_value(label + "exit time", trade.exit_time,
                              bars[exit_bar].timestamp);
        return result;
    };

    int a_seen = 0;
    int b_seen = 0;
    int turn_seen = 0;
    int limit_seen = 0;
    int stop_seen = 0;
    int cleanup_seen = 0;
    double turn_quantity = 0.0;
    const bool limit_filled = row.path != ExitPath::stop_then_cleanup;
    const int stop_bar = row.path == ExitPath::both_on_bar_three ? 3 : 4;
    for (int i = 0; i < book.trade_count(); ++i) {
        const auto trade = book.get_trade(i);
        const std::string label = where + "trade " + std::to_string(i) + " ";
        if (trade.entry_id == "A") {
            ++a_seen;
            ok &= check_trade(trade, label, "A", "__close__A", row.held_long,
                              1, 3, 1.0, bars[3].open);
        } else if (trade.entry_id == "B") {
            ++b_seen;
            ok &= check_trade(trade, label, "B", row.turn_id(), row.held_long,
                              2, 3, 1.0, bars[3].open);
        } else if (trade.entry_id == row.turn_id()) {
            ++turn_seen;
            turn_quantity += trade.qty;
            if (trade.exit_id == "LIM") {
                ++limit_seen;
                ok &= check_trade(trade, label, row.turn_id(), "LIM",
                                  !row.held_long, 3, 3, 0.5, limit);
            } else if (trade.exit_id == "STP") {
                ++stop_seen;
                ok &= check_trade(trade, label, row.turn_id(), "STP",
                                  !row.held_long, 3, stop_bar, 0.5, stop);
            } else if (trade.exit_id == "__close__") {
                ++cleanup_seen;
                ok &= check_trade(trade, label, row.turn_id(), "__close__",
                                  !row.held_long, 3, 6, 0.5, bars[6].open);
            } else {
                ok &= check_value(label + "exit ID", trade.exit_id,
                                  std::string("LIM or STP"));
            }
        } else {
            ok &= check_value(label + "entry ID", trade.entry_id,
                              std::string("A, B or ") + row.turn_id());
        }
    }

    const double turn_sign = row.held_long ? -1.0 : 1.0;
    const double expected_after_three =
        row.path == ExitPath::both_on_bar_three ? 0.0 :
        row.path == ExitPath::limit_then_stop ? turn_sign * 0.5 : turn_sign;
    const double expected_after_four =
        row.path == ExitPath::stop_then_cleanup ? turn_sign * 0.5 : 0.0;
    const double expected_after_five =
        row.path == ExitPath::stop_then_cleanup ? turn_sign * 0.5 : 0.0;
    ok &= check_value(where + "A trades", a_seen, 1);
    ok &= check_value(where + "B trades", b_seen, 1);
    ok &= check_value(where + "turn trades", turn_seen, 2);
    ok &= check_value(where + "turn quantity", turn_quantity, 1.0);
    ok &= check_value(where + "LIM fills", limit_seen, limit_filled ? 1 : 0);
    ok &= check_value(where + "STP fills", stop_seen, 1);
    ok &= check_value(where + "cleanup fills", cleanup_seen, limit_filled ? 0 : 1);
    ok &= check_value(where + "closed trades", book.closed_trade_count(), 4U);
    ok &= check_value(where + "position after bar 3", book.positions[3],
                      expected_after_three);
    ok &= check_value(where + "position after bar 4", book.positions[4],
                      expected_after_four);
    ok &= check_value(where + "position after bar 5", book.positions[5],
                      expected_after_five);
    ok &= check_value(where + "position after cleanup", book.positions[6], 0.0);
    ok &= check_value(where + "final position", book.live_position_size(), 0.0);
    ok &= check_value(where + "final working requests",
                      static_cast<std::size_t>(book.pending_order_count()), 0U);
    std::cout << (ok ? "PASS " : "FAIL ") << row.name << '\n';
    return ok ? 0 : 1;
}
} // namespace

int main() {
    // The first case uses default quantities for all three entries. Swapping
    // IDs and direction separates first-in-line from a preference for a label;
    // a larger base must not be added to the first entry after it has closed.
    const Case cases[] = {
        {"one slot", true, "x", "y", omitted, 1, omitted, false, false},
        {"one slot, mirrored", false, "y", "x", 5, 2.5, 4, false, false},
        {"released slot", true, "x", "y", 3, 2, 4.5, false, true},
        {"two free slots", true, "x", "y", 3, 2, 4.5, true, false},
    };
    int status = 0;
    for (const auto& c : cases) {
        try {
            const int result = run(c);
            if (result > status) status = result;
        } catch (const std::exception& e) {
            std::cerr << "NOT COMPARED " << c.name << ": " << e.what() << '\n';
            status = 2;
        }
    }
    const MeasuredTurn turns[] = {
        // measured on TradingView with owned scripts (2026-12-03)
        {"A1", true, false},
        // measured on TradingView with owned scripts (2026-12-03)
        {"A2", true, true},
        // measured on TradingView with owned scripts (2026-12-03)
        {"A1m", false, false},
        // measured on TradingView with owned scripts (2026-12-03)
        {"A2m", false, true},
    };
    for (const auto row : turns) {
        const int result = run_measured(row);
        if (result > status) status = result;
    }
    const PartialExitRow partials[] = {
        // measured on TradingView with owned scripts (2026-12-05)
        {"P1 long", true, 0.50, ExitPath::both_on_bar_three},
        // measured on TradingView with owned scripts (2026-12-05)
        {"P1 short", false, 0.50, ExitPath::both_on_bar_three},
        // measured on TradingView with owned scripts (2026-12-05)
        {"P2 long", true, 0.25, ExitPath::limit_then_stop},
        // measured on TradingView with owned scripts (2026-12-05)
        {"P2 short", false, 0.25, ExitPath::limit_then_stop},
        // measured on TradingView with owned scripts (2026-12-05)
        {"P3 long", true, 0.75, ExitPath::stop_then_cleanup},
        // measured on TradingView with owned scripts (2026-12-05)
        {"P3 short", false, 0.75, ExitPath::stop_then_cleanup},
    };
    for (const auto row : partials) {
        const int result = run_partial_exits(row);
        if (result > status) status = result;
    }
    return status;
}
