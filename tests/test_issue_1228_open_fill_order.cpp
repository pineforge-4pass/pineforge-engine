#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <variant>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 90000000, period = 900000;

template<class Tag, auto Member> struct MemberRead {
    friend auto member(Tag) { return Member; }
};
struct AdapterOf { friend auto member(AdapterOf); };
template struct MemberRead<AdapterOf, &source::PineStrategyHost::adapter_>;

enum class Shape { RawSell, RawBuy, FlatEntries, CancelEarlier, ResizeEarlier, AfterCancel, RawBetween,
                   SameFirst, OppositeFirst, ReturnClose, SpentClose,
                   Single, Twice, WithStop, CloseFirst, Near, Group, CloseGroup, CancelNear };
enum class Leg { None, Distant, Near, ClearThrough, Gap, Through, AfterGap, AfterThrough, Unreached };

struct Row {
    const char* name;
    Shape shape;
    int seed;  // Side of the position at the call.
    Leg leg = Leg::None;
    int cap = 1;
};

bool after(Leg leg) { return leg == Leg::AfterGap || leg == Leg::AfterThrough; }
bool gap(Leg leg) { return leg == Leg::Gap || leg == Leg::AfterGap; }
bool percent(Shape s) { return s == Shape::SameFirst || s == Shape::OppositeFirst; }
bool limits(Shape s) { return s >= Shape::Near; }
bool one_turn(Shape s) { return s >= Shape::Single && s <= Shape::CloseFirst; }
bool close_after_entries(Shape s) { return s == Shape::ReturnClose || s == Shape::SpentClose; }
double fixed_units(Shape s) { return close_after_entries(s) ? 32 : 1; }

struct Fill {
    std::string id;
    double closed, opened;
    bool at_open;
    std::uint64_t ordinal = 0;
    int bar = -1;
    NativePathPhase phase = NativePathPhase::None;
};
struct Portion { std::string entry, exit; bool was_long; double units; int born; };

class OpenRead final : public source::PineStrategyHost {
public:
    OpenRead(Row row, bool comment) : row(row), comment(comment) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 10000;
        cfg.default_qty_type = static_cast<int>(percent(row.shape)
            ? QtyType::PERCENT_OF_EQUITY : QtyType::FIXED);
        cfg.default_qty_value = percent(row.shape) ? 5 : fixed_units(row.shape);
        cfg.pyramiding = row.cap;
        cfg.margin_long = cfg.margin_short = 100;
        cfg.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        cfg.commission_value = close_after_entries(row.shape) ? 0.25 : 0;
        cfg.process_orders_on_close = cfg.calc_on_order_fills = false;
        configure_pine_strategy(cfg);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1.0);
    }

    void flatten() {
        if (comment) strategy_close("", "ca");
        else strategy_close_all();
    }
    std::string ca() const { return comment ? "__pine_close_all" : "__close__"; }
    void bracket(double mark, bool earlier_bar) {
        const bool buy = row.seed < 0;
        const double offset = earlier_bar || row.leg == Leg::Distant ? 50
            : gap(row.leg) || row.leg == Leg::Near ? 1 : -1;
        const char* id = buy ? "XS" : "XL";
        strategy_exit(id, buy ? "S" : "L", buy ? 10 : 250, mark + (buy ? offset : -offset),
                      na, na, na, 100, id);
    }
    void commands(const Bar& bar) {
        const bool held_long = row.seed > 0;
        const auto entry = [&](bool buy) { strategy_entry(buy ? "L" : "S", buy); };
        if (percent(row.shape)) {
            if (!after(row.leg)) bracket(bar.close, false);
            const bool first = row.shape == Shape::SameFirst ? held_long : !held_long;
            entry(first);
            entry(!first);
            if (after(row.leg)) bracket(bar.close, false);
        } else if (row.shape == Shape::FlatEntries) {
            entry(false);
            entry(true);
        } else if (row.shape >= Shape::CancelEarlier && row.shape <= Shape::RawBetween) {
            if (row.shape == Shape::AfterCancel) strategy_order("rest", true, 1, 50);
            strategy_entry("S", false, na, na, 2);
            if (row.shape == Shape::AfterCancel) strategy_cancel("rest");
            if (row.shape == Shape::RawBetween) strategy_order("raw", true, 1);
            strategy_entry("L", true, na, na, 3);
            if (row.shape == Shape::CancelEarlier) strategy_cancel("S");
            if (row.shape == Shape::ResizeEarlier) strategy_entry("S", false, na, na, 4);
        } else if (row.shape == Shape::RawSell || row.shape == Shape::RawBuy) {
            const bool buy = row.shape == Shape::RawBuy;
            strategy_order(buy ? "L" : "S", buy, na);
            strategy_order(buy ? "S" : "L", !buy, na);
        } else if (close_after_entries(row.shape)) {
            strategy_entry("S", !held_long);
            if (row.shape == Shape::ReturnClose) strategy_entry("T", held_long);
            else if (row.leg == Leg::Unreached) {
                strategy_entry("T", held_long, na, held_long ? 300 : 25);
                if (row.cap > 1) {
                    for (const auto& order : native_working_requests()) {
                        if (order.definition->request.label == "T"
                            && std::holds_alternative<native_order::Stop>(order.definition->request.trigger))
                            resting = true;
                    }
                }
            }
            flatten();
        } else if (one_turn(row.shape)) {
            if (row.shape == Shape::CloseFirst) flatten();
            strategy_entry(row.shape == Shape::WithStop ? "B" : "turn", !held_long);
            if (row.shape == Shape::Twice) strategy_entry("turn", !held_long);
            if (row.shape == Shape::WithStop) strategy_entry("L", true, na, 300);
            if (row.shape != Shape::CloseFirst) flatten();
        } else {
            const bool grouped = row.shape != Shape::Near;
            if (row.shape == Shape::Group) strategy_cancel_all();
            if (row.shape == Shape::CloseGroup) flatten();
            strategy_entry("Near", false, 102, na, 1, {}, grouped ? "G" : "", grouped ? 1 : 0);
            if (grouped) {
                strategy_entry("Middle", false, 106, na, 1, {}, "G", 1);
                strategy_entry("Far", false, 110, na, 1, {}, "G", 1);
            }
            if (row.shape == Shape::CancelNear) strategy_cancel("Near");
        }
    }
    void on_source_bar(const Bar& bar) override {
        const int i = pine_bar_index();
        if (i == 0 && row.seed) {
            const char* id = one_turn(row.shape) ? "base"
                : close_after_entries(row.shape) || row.seed > 0 ? "L" : "S";
            strategy_entry(id, row.seed > 0);
        }
        if (i == 1 && percent(row.shape)) bracket(bar.close, true);
        if (i == 2) {
            before = live_position_size();
            watching = true;
            commands(bar);
        }
        if (i == 3) {
            watching = false;
            position = live_position_size();
            for (std::size_t j = 0; j < closed_trade_count(); ++j) {
                const auto t = get_trade(static_cast<int>(j));
                portions.push_back({t.entry_id, t.exit_id, t.is_long, t.qty, t.entry_bar_index});
                if (t.exit_bar_index != i) other_bar = true;
            }
            strategy_cancel_all();
            strategy_close_all();
        }
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        if (!watching) return;
        auto id = e.request().label;
        if (id == "__pine_close_all" && comment && e.request().comment != "ca")
            id += ":wrong comment";
        if ((id == "XS" || id == "XL") && e.request().comment != id) id += ":wrong comment";
        fills.push_back({id, std::abs(e.closed_units), e.opened_units,
                         e.cursor.point.path_phase == NativePathPhase::Open
                         && e.interval_open_ms() == start + 3 * period, e.ordinal});
    }
    Row row;
    bool comment, watching = false, other_bar = false, resting = false;
    double before = na, position = na;
    std::vector<Fill> fills;
    std::vector<Portion> portions;
};

int compare(Row row, bool comment, bool magnified) {
    OpenRead read(row, comment);
    std::vector<Bar> bars;
    for (int i = 0; i < 6; ++i) {
        const double mark = !percent(row.shape) || i < 2 ? 100 : row.seed > 0 ? 150 : 75;
        const double open = i != 3 ? mark : row.leg == Leg::ClearThrough ? mark + 2
            : (gap(row.leg) || row.leg == Leg::Distant) ? mark - 2 * row.seed : mark;
        const double rise = !limits(row.shape) || i != 3 ? 0.25
            : row.shape == Shape::Group || row.shape == Shape::CloseGroup ? 11 : 3;
        const int slices = magnified ? 3 : 1;
        for (int j = 0; j < slices; ++j) {
            bars.push_back({open, open + rise, open - 0.25, open, 1000,
                            start + i * period + j * period / slices});
        }
    }
    read.run(bars.data(), static_cast<int>(bars.size()), magnified ? "5" : "15", "15", magnified);
    const double seed = percent(row.shape) ? 5 : fixed_units(row.shape);
    const double own = percent(row.shape) ? (row.seed > 0 ? 3 : 6) : fixed_units(row.shape);
    const auto ca = read.ca();
    const std::string held = row.seed > 0 ? "L" : "S", turn = row.seed > 0 ? "S" : "L";
    std::vector<Fill> fills;
    std::vector<Portion> portions;
    double position = 0;
    switch (row.shape) {
    case Shape::RawSell: case Shape::RawBuy: case Shape::FlatEntries:
        position = row.shape == Shape::FlatEntries ? own : 0;
        fills = {{"L", 0, own + position, true}, {"S", own, 0, true}};
        portions = {{"L", "S", true, own, 3}};
        break;
    case Shape::SameFirst:
        fills = {{turn, seed, -row.seed * own, true}};
        portions = {{held, turn, row.seed > 0, seed, 1}};
        position = -row.seed * own;
        break;
    // Measured on TradingView with owned scripts, 2026-12-02
    case Shape::CancelEarlier:
        fills = {{"L", 0, 5, true}};
        position = 5;
        break;
    case Shape::ResizeEarlier:
        fills = {{"L", 0, 5, true}, {"S", 5, -2, true}};
        portions = {{"L", "S", true, 5, 3}};
        position = -2;
        break;
    case Shape::AfterCancel:
        fills = {{"L", 0, 3, true}, {"S", 2, 0, true}};
        portions = {{"L", "S", true, 2, 3}};
        position = 1;
        break;
    case Shape::RawBetween:
        fills = {{"raw", 0, 1, true}, {"L", 0, 5, true}, {"S", 2, 0, true}};
        portions = {{"raw", "S", true, 1, 3}, {"L", "S", true, 1, 3}};
        position = 4;
        break;
    case Shape::OppositeFirst:
        if (row.seed > 0) {
            fills = {{"L", 0, own * 2, true}, {"S", seed + own, 0, true}};
            portions = {{"L", "S", true, seed, 1}, {"L", "S", true, own, 3}};
            position = own;
            if (row.leg == Leg::Gap) {
                fills.push_back({"XL", own, own - seed, true});
                portions.push_back({"L", "XL", true, own, 3});
                position -= seed;
            }
        } else {
            fills = {{"L", seed, own, true}};
            portions = {{"S", "L", false, seed, 1}, {"L", "S", true, own, 3}};
            const double extra = after(row.leg) ? seed : 0;
            if (extra) {
                fills.push_back({"XS", 0, extra, true});
                portions.push_back({"XS", "S", true, extra, 3});
            }
            fills.push_back({"S", own + extra, extra - own, true});
            position = extra - own;
        }
        break;
    case Shape::ReturnClose:
        if (row.seed > 0) {
            fills = {{"T", 0, own * 2, true}, {"S", seed + own, 0, true}, {ca, own, 0, true}};
            portions = {{"L", "S", true, seed, 1}, {"T", "S", true, own, 3},
                        {"T", ca, true, own, 3}};
        } else {
            fills = {{"S", seed, own, true}, {ca, 0, seed, true}, {"T", own + seed, 0, true}};
            portions = {{"L", "S", false, seed, 1}, {"S", "T", true, own, 3},
                        {ca, "T", true, seed, 3}};
        }
        break;
    case Shape::SpentClose:
        position = -row.seed * own;
        fills = {{"S", seed, position, true}};
        portions = {{"L", "S", row.seed > 0, seed, 1}};
        break;
    case Shape::Single: case Shape::Twice: case Shape::WithStop: case Shape::CloseFirst: {
        const std::string id = row.shape == Shape::WithStop ? "B" : "turn";
        position = row.shape == Shape::Twice ? 0 : -row.seed * own;
        if (row.shape == Shape::CloseFirst) {
            fills.push_back({ca, seed, 0, true});
            fills.push_back({id, 0, -own, true});
        } else fills.push_back({id, seed, position, true});
        portions.push_back({"base", row.shape == Shape::CloseFirst ? ca : id, row.seed > 0, seed, 1});
        break;
    }
    case Shape::Near: case Shape::Group: case Shape::CloseGroup: case Shape::CancelNear:
        if (row.shape == Shape::CloseGroup) {
            fills.push_back({ca, seed, 0, true});
            portions.push_back({"L", ca, true, seed, 1});
        }
        if (row.shape != Shape::CancelNear) {
            fills.push_back({"Near", 0, -own, false});
            position = -own;
        }
        break;
    }
    const std::string name = std::string(row.name) + (comment ? "/comment" : "/plain")
        + (magnified ? "/magnified" : "/chart");
    if (row.leg == Leg::Unreached && row.cap > 1 && !read.resting) {
        std::fprintf(stderr, "NOT COMPARED %s: working T stops 0 expected 1 before the close\n", name.c_str());
        return 1;
    }
    if (!read.last_error().empty() || read.before != row.seed * seed || std::isnan(read.position)) {
        std::fprintf(stderr, "NOT COMPARED %s: seed %g expected %g, position %g expected %g, error %s\n",
                     name.c_str(), read.before, row.seed * seed, read.position, position,
                     read.last_error().c_str());
        return 1;
    }
    if (read.fills.size() != fills.size() || read.portions.size() != portions.size()) {
        std::fprintf(stderr, "FAIL %s: fills %zu expected %zu, trades %zu expected %zu; "
                     "NOT COMPARED: row counts differ\n", name.c_str(), read.fills.size(),
                     fills.size(), read.portions.size(), portions.size());
        return 1;
    }
    // A close can notify its child during its own callback. The broker
    // ordinal names the execution order even for nested notifications.
    std::sort(read.fills.begin(), read.fills.end(),
              [](const Fill& a, const Fill& b) { return a.ordinal < b.ordinal; });
    for (std::size_t i = 0; i < fills.size(); ++i) {
        const auto& a = read.fills[i]; const auto& b = fills[i];
        if (a.id != b.id || a.closed != b.closed || a.opened != b.opened || a.at_open != b.at_open) {
            std::fprintf(stderr, "FAIL %s fill %zu: %s %g/%g open=%d expected %s %g/%g open=%d\n",
                         name.c_str(), i, a.id.c_str(), a.closed, a.opened, a.at_open,
                         b.id.c_str(), b.closed, b.opened, b.at_open);
            return 1;
        }
    }
    for (std::size_t i = 0; i < portions.size(); ++i) {
        const auto& a = read.portions[i]; const auto& b = portions[i];
        if (a.entry != b.entry || a.exit != b.exit || a.was_long != b.was_long
            || a.units != b.units || a.born != b.born || read.other_bar) {
            std::fprintf(stderr, "FAIL %s trade %zu: %s/%s long=%d qty=%g bar=%d "
                         "expected %s/%s long=%d qty=%g bar=%d\n", name.c_str(), i,
                         a.entry.c_str(), a.exit.c_str(), a.was_long, a.units, a.born,
                         b.entry.c_str(), b.exit.c_str(), b.was_long, b.units, b.born);
            return 1;
        }
    }
    if (read.position != position) {
        std::fprintf(stderr, "FAIL %s: position %g expected %g\n", name.c_str(), read.position, position);
        return 1;
    }
    const auto total = portions.size() + (position != 0.0);
    if (read.closed_trade_count() != total || read.live_position_size() != 0.0) {
        std::fprintf(stderr, "FAIL %s cleanup: trades %zu expected %zu, position %g expected flat; "
                     "NOT COMPARED: cleanup row\n", name.c_str(), read.closed_trade_count(),
                     total, read.live_position_size());
        return 1;
    }
    if (position != 0.0) {
        const std::string entry = limits(row.shape) ? "Near"
            : one_turn(row.shape) ? (row.shape == Shape::WithStop ? "B" : "turn")
            : row.shape == Shape::SpentClose ? "S"
            : row.leg == Leg::Gap && row.seed > 0 && row.shape == Shape::OppositeFirst ? "XL"
            : position > 0.0 ? "L" : "S";
        const auto t = read.get_trade(static_cast<int>(total - 1));
        if (t.entry_id != entry || t.exit_id != "__close__" || t.is_long != (position > 0.0)
            || t.qty != std::abs(position) || t.entry_bar_index != 3 || t.exit_bar_index != 4) {
            std::fprintf(stderr, "FAIL %s cleanup: %s/%s long=%d qty=%g bars=%d/%d, "
                         "expected %s/__close__ long=%d qty=%g bars=3/4\n", name.c_str(),
                         t.entry_id.c_str(), t.exit_id.c_str(), t.is_long, t.qty, t.entry_bar_index,
                         t.exit_bar_index, entry.c_str(), position > 0.0, std::abs(position));
            return 1;
        }
    }
    std::fprintf(stderr, "PASS %s\n", name.c_str());
    return 0;
}

class CancelLife final : public source::PineStrategyHost {
public:
    explicit CancelLife(bool on_fill) : on_fill(on_fill) {
        source::PineStrategyConfig cfg;
        cfg.calc_on_order_fills = on_fill;
        cfg.pyramiding = 5;
        cfg.default_qty_value = 1;
        configure_pine_strategy(cfg);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
    }
    void on_source_bar(const Bar&) override {
        auto& adapter = this->*member(AdapterOf{});
        if (on_fill && pine_bar_index() == 0) {
            strategy_order("wake", true, 1);
            strategy_order("bell", false, 1, 102);
            return;
        }
        if (on_fill && !adapter.fixture_coof_recalc_active()) return;
        if (phase == 0 && pine_bar_index() == 1 && (!on_fill || cause == "wake")) {
            strategy_entry("repeat", true, na, na, 2);
            strategy_entry("withdraw", true, 50, na, 1);
            strategy_cancel("withdraw");
            for (const auto& order : native_working_requests()) {
                if (order.definition->request.label == "repeat") repeat_after_cut = true;
                if (order.definition->request.label == "withdraw") withdraw_after_cut = true;
            }
            if (!on_fill) strategy_cancel("repeat");
            ++phase;
        } else if (phase == 1 && (on_fill ? pine_bar_index() == 1 && cause == "bell" : pine_bar_index() == 2)) {
            strategy_entry("repeat", true, na, na, 2);
            ++phase;
        }
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        if (e.interval_open_ms() != start + period) return;
        cause = e.request().label;
        if (e.request().label == "wake") wake = true;
        if (e.request().label == "bell") bell = true;
    }
    bool on_fill, wake = false, bell = false;
    bool repeat_after_cut = false, withdraw_after_cut = false;
    std::string cause;
    int phase = 0;
};

int cancel_life(bool on_fill) {
    CancelLife read(on_fill);
    const Bar bars[] = {{100, 101, 99, 100, 10, start},
                        {100, 104, 99, 100, 10, start + period},
                        {100, 101, 99, 100, 10, start + 2 * period},
                        {100, 101, 99, 100, 10, start + 3 * period}};
    read.run(bars, 4, "15", "15", false);
    const auto name = on_fill ? "cancel then fill callback" : "cancel then later bar";
    if (!read.last_error().empty() || read.phase != 2 || (on_fill && !(read.wake && read.bell))) {
        std::fprintf(stderr, "NOT COMPARED %s: phases %d expected 2, opening/touch %d/%d expected %d/%d, error %s\n",
                     name, read.phase, int(read.wake), int(read.bell), int(on_fill), int(on_fill),
                     read.last_error().c_str());
        return 1;
    }
    if (!read.repeat_after_cut || read.withdraw_after_cut) {
        std::fprintf(stderr, "FAIL %s: repeat/withdraw after cancel %d/%d expected 1/0\n",
                     name, int(read.repeat_after_cut), int(read.withdraw_after_cut));
        return 1;
    }
    std::fprintf(stderr, "PASS %s\n", name);
    return 0;
}

enum class BookCase {
    LiveTurn, EmptyReturn, NamedReturn, QueuedTurn, MirrorTurn, NarrowTurn,
    ClosingPrint, ShortReopen, MoreReopens
};

class ExtraCalls final : public source::PineStrategyHost {
public:
    explicit ExtraCalls(BookCase kind) : kind(kind) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1;
        cfg.pyramiding = kind == BookCase::LiveTurn || kind == BookCase::MirrorTurn
            || kind == BookCase::NarrowTurn ? 2
            : kind == BookCase::ClosingPrint ? 5
            : kind == BookCase::QueuedTurn || kind >= BookCase::ShortReopen ? 5 : 1;
        cfg.margin_long = cfg.margin_short = 100;
        cfg.commission_type = static_cast<int>(CommissionType::CASH_PER_ORDER);
        cfg.commission_value = 0;
        cfg.process_orders_on_close = kind == BookCase::ClosingPrint;
        cfg.calc_on_order_fills = false;
        configure_pine_strategy(cfg);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            const bool seed_long = kind == BookCase::LiveTurn
                || kind == BookCase::QueuedTurn || kind == BookCase::NarrowTurn;
            strategy_entry(kind == BookCase::EmptyReturn ? "" : "seed", seed_long);
        }
        if (pine_bar_index() != 2) return;
        before = live_position_size();
        if (kind == BookCase::ClosingPrint) {
            strategy_entry("back", false, na, na, 1);
            strategy_entry("turn", true, na, na, 1);
            strategy_close_all();
            strategy_entry("turn", true, na, na, 2, "amended");
        } else if (kind >= BookCase::ShortReopen) {
            strategy_entry("back", false, na, na, 1);
            if (kind == BookCase::MoreReopens) strategy_entry("another", false, na, na, 1);
            strategy_entry("turn", true, na, na, 1);
        } else if (kind == BookCase::LiveTurn || kind == BookCase::QueuedTurn
                   || kind == BookCase::MirrorTurn || kind == BookCase::NarrowTurn) {
            const bool turn_long = kind == BookCase::MirrorTurn;
            strategy_entry("turn", turn_long);
            strategy_close_all();
            if (turn_long) {
                strategy_order("high", false, 1, 150);
                strategy_order("low", true, 1, 50);
            } else {
                strategy_order("low", true, 1, 50);
                strategy_order("high", false, 1, 150);
            }
            for (const auto& order : native_working_requests()) {
                const auto& r = order.definition->request;
                if ((r.label == "low" || r.label == "high")
                    && std::holds_alternative<native_order::Limit>(r.trigger)) ++resting;
                if (r.label == "__close__")
                    parent = kind == BookCase::LiveTurn || kind == BookCase::MirrorTurn
                        || kind == BookCase::NarrowTurn
                        ? std::holds_alternative<native_order::Reduce>(r.intent)
                        : std::holds_alternative<native_order::Flatten>(r.intent);
            }
            if (kind == BookCase::NarrowTurn) {
                strategy_entry("turn", turn_long, na, na, na, "default recall");
                for (const auto& order : native_working_requests()) {
                    const auto& r = order.definition->request;
                    if (r.label == "__close__" && std::holds_alternative<native_order::Reduce>(r.intent))
                        kept_close = true;
                    if (r.label == "turn") turn_note = r.comment;
                }
            } else
                strategy_entry("turn", turn_long, na, na, 2, "amended");
        } else {
            const bool empty = kind == BookCase::EmptyReturn;
            strategy_entry("other", true);
            strategy_entry("turn", true);
            strategy_entry(empty ? "" : "seed", false);
            queued = pending_order_count();
            if (empty) {
                strategy_close("turn");
                strategy_close_all();
            } else {
                strategy_close("seed");
            }
            visible = pending_order_count();
            auto working = native_working_requests();
            std::sort(working.begin(), working.end(), [](const auto& a, const auto& b) {
                return a.definition->priority < b.definition->priority;
            });
            for (const auto& order : working) published.push_back(order.definition->request.label);
        }
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        const auto event_bar = kind == BookCase::ClosingPrint ? start + 2 * period : start + 3 * period;
        if (e.interval_open_ms() != event_bar) return;
        auto label = e.request().label;
        if (label == "turn" && (kind == BookCase::LiveTurn || kind == BookCase::QueuedTurn
                                || kind == BookCase::MirrorTurn || kind == BookCase::NarrowTurn
                                || kind == BookCase::ClosingPrint))
            label += ":" + e.request().comment;
        fills.push_back({label, std::abs(e.closed_units), e.opened_units,
                         e.cursor.point.path_phase == NativePathPhase::Open, e.ordinal});
    }
    BookCase kind;
    double before = na;
    int resting = 0, queued = 0, visible = 0;
    bool parent = false;
    bool kept_close = false;
    std::string turn_note = "missing";
    std::vector<std::string> published;
    std::vector<Fill> fills;
};

int extra_calls(BookCase kind, const char* name) {
    ExtraCalls read(kind);
    std::vector<Bar> bars;
    for (int i = 0; i < 5; ++i)
        bars.push_back({100, 101, 99, 100, 10, start + i * period});
    read.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    const bool recalled = kind == BookCase::LiveTurn || kind == BookCase::QueuedTurn
        || kind == BookCase::MirrorTurn || kind == BookCase::NarrowTurn;
    const double seed = kind == BookCase::MirrorTurn ? -1 : recalled ? 1 : -1;
    const bool named = kind == BookCase::NamedReturn || kind == BookCase::EmptyReturn;
    if (kind == BookCase::ClosingPrint) {
        if (!read.last_error().empty() || read.before != -1 || read.fills.size() != 2) {
            std::fprintf(stderr, "NOT COMPARED %s: seed %g/-1, fills %zu/2, error %s\n",
                         name, read.before, read.fills.size(), read.last_error().c_str());
            return 1;
        }
        // At the closing print the amended turn fills first, closing 1 and opening 1, then "back" closes 1 and
        // opens nothing; measured on TradingView with owned scripts (2026-12-04)
        if (read.fills[0].id != "turn:amended" || read.fills[1].id != "back"
            || read.fills[0].at_open || read.fills[1].at_open
            || read.fills[0].closed != 1 || read.fills[0].opened != 1
            || read.fills[1].closed != 1 || read.fills[1].opened != 0) {
            std::fprintf(stderr, "FAIL %s: order %s %g/%g, %s %g/%g expected turn:amended 1/1, back 1/0 at close\n",
                         name, read.fills[0].id.c_str(), read.fills[0].closed, read.fills[0].opened,
                         read.fills[1].id.c_str(), read.fills[1].closed, read.fills[1].opened);
            return 1;
        }
        std::fprintf(stderr, "PASS %s\n", name);
        return 0;
    }
    if (!read.last_error().empty() || read.before != seed || (recalled && (!read.parent || read.resting != 2))
        || (named && read.queued != 3)) {
        std::fprintf(stderr, "NOT COMPARED %s: seed %g/%g, close %d/%d, resting %d/%d, queued %d/%d, error %s\n",
                     name, read.before, seed, int(read.parent), int(recalled), read.resting, recalled ? 2 : 0,
                     read.queued, named ? 3 : 0, read.last_error().c_str());
        return 1;
    }
    if (named) {
        const std::vector<std::string> expected = kind == BookCase::NamedReturn
            ? std::vector<std::string>{"other", "turn", "__close__seed", "seed"} : std::vector<std::string>{};
        if (read.visible != 4 || read.published != expected) {
            std::fprintf(stderr, "FAIL %s: visible %d/4, published %zu/%zu; actual:", name, read.visible,
                         read.published.size(), expected.size());
            for (const auto& id : read.published) std::fprintf(stderr, " [%s]", id.c_str());
            std::fprintf(stderr, "; expected:");
            for (const auto& id : expected) std::fprintf(stderr, " [%s]", id.c_str());
            if (read.published.size() != expected.size())
                std::fprintf(stderr, "; NOT COMPARED: published row counts differ");
            std::fprintf(stderr, "\n");
            return 1;
        }
        if (kind == BookCase::EmptyReturn) {
            if (read.fills.empty()) {
                std::fprintf(stderr, "NOT COMPARED %s: opening fills 0 expected at least one\n", name);
                return 1;
            }
            for (const auto& fill : read.fills) if (fill.id == "__close__") {
                std::fprintf(stderr, "FAIL %s: full close traded %g/%g expected no fill\n", name, fill.closed, fill.opened);
                return 1;
            }
        }
        std::fprintf(stderr, "PASS %s\n", name);
        return 0;
    }
    if (kind == BookCase::NarrowTurn && (!read.kept_close || read.turn_note != "default recall")) {
        std::fprintf(stderr, "FAIL %s: reduction %d/1, live turn comment [%s] expected default recall\n",
                     name, int(read.kept_close), read.turn_note.c_str());
        return 1;
    }
    std::sort(read.fills.begin(), read.fills.end(), [](const Fill& a, const Fill& b) { return a.ordinal < b.ordinal; });
    auto expected = recalled ? std::vector<Fill>{{kind == BookCase::NarrowTurn ? "turn:default recall" : "turn:amended",
                                                  1, kind == BookCase::MirrorTurn ? 1.0 : -1.0, true}}
        : std::vector<Fill>{{"turn", 1, 2, true}, {"back", 1, 0, true}};
    // The default turn call fills once, closing 1 and opening nothing, so the position ends flat;
    // measured on TradingView with owned scripts (2026-12-04)
    if (kind == BookCase::NarrowTurn) expected.front().opened = 0;
    if (kind == BookCase::MoreReopens) {
        expected.front().opened = 3;
        expected.push_back({"another", 1, 0, true});
    }
    if (read.fills.size() != expected.size()) {
        std::fprintf(stderr, "FAIL %s: fills %zu expected %zu; NOT COMPARED: row counts differ\n",
                     name, read.fills.size(), expected.size());
        return 1;
    }
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& a = read.fills[i]; const auto& b = expected[i];
        if (a.id != b.id || a.closed != b.closed || a.opened != b.opened || !a.at_open) {
            std::fprintf(stderr, "FAIL %s: [%s] %g/%g open=%d expected [%s] %g/%g open=1\n", name,
                         a.id.c_str(), a.closed, a.opened, int(a.at_open), b.id.c_str(), b.closed, b.opened);
            return 1;
        }
    }
    std::fprintf(stderr, "PASS %s\n", name);
    return 0;
}

enum class AnyCase {
    EntryOff, EntryOn, OrderOff, OrderOn, Fifo, Mirror, MirrorOn, FifoMirror
};

class AnyReversalRead final : public source::PineStrategyHost {
public:
    explicit AnyReversalRead(AnyCase kind) : kind(kind) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1;
        cfg.pyramiding = 3;
        cfg.margin_long = cfg.margin_short = 100;
        cfg.close_entries_rule_any = kind != AnyCase::Fifo
            && kind != AnyCase::FifoMirror;
        cfg.calc_on_order_fills = kind == AnyCase::EntryOn
            || kind == AnyCase::OrderOn || kind == AnyCase::MirrorOn;
        cfg.process_orders_on_close = false;
        configure_pine_strategy(cfg);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 0.5);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) {
            const bool long_seed = kind == AnyCase::Mirror
                || kind == AnyCase::MirrorOn || kind == AnyCase::FifoMirror;
            if (kind == AnyCase::OrderOff || kind == AnyCase::OrderOn) {
                strategy_order("a", long_seed, 1);
                strategy_order("b", long_seed, 1);
            } else {
                strategy_entry("a", long_seed, na, na, 1);
                strategy_entry("b", long_seed, na, na, 1);
            }
        }
        if (pine_bar_index() == 2) {
            before = live_position_size();
            strategy_close("b", {}, na, 50);
            if (kind == AnyCase::OrderOff || kind == AnyCase::OrderOn)
                strategy_order("turn", kind != AnyCase::Mirror
                                         && kind != AnyCase::MirrorOn
                                         && kind != AnyCase::FifoMirror, 2);
            else
                strategy_entry("turn", kind != AnyCase::Mirror
                                         && kind != AnyCase::MirrorOn
                                         && kind != AnyCase::FifoMirror, na, na, 2);
        }
        if (pine_bar_index() == 4) {
            after = live_position_size();
            for (std::size_t j = 0; j < closed_trade_count(); ++j)
                closed_entries.push_back(get_trade(static_cast<int>(j)).entry_id);
            strategy_cancel_all();
            strategy_close_all();
        }
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        if (e.interval_open_ms() == start + 3 * period)
            fills.push_back({e.request().label, std::abs(e.closed_units), e.opened_units,
                             e.cursor.point.path_phase == NativePathPhase::Open, e.ordinal});
    }
    AnyCase kind;
    double before = na, after = na;
    std::vector<Fill> fills;
    std::vector<std::string> closed_entries;
};

int any_reversal(AnyCase kind, const char* name) {
    AnyReversalRead read(kind);
    const Bar bars[] = {{100, 101, 99, 100, 10, start},
                        {100, 101, 99, 100, 10, start + period},
                        {100, 101, 99, 100, 10, start + 2 * period},
                        {100, 101, 99, 100, 10, start + 3 * period},
                        {100, 101, 99, 100, 10, start + 4 * period}};
    read.run(bars, 5, "15", "15", false);
    if (!read.last_error().empty()
        || read.before != (kind == AnyCase::Mirror || kind == AnyCase::MirrorOn || kind == AnyCase::FifoMirror ? 2 : -2)
        || std::isnan(read.after)) {
        std::fprintf(stderr, "NOT COMPARED %s: before/after %g/%g, error %s\n",
                     name, read.before, read.after, read.last_error().c_str());
        return 1;
    }
    const bool any = kind == AnyCase::EntryOff || kind == AnyCase::EntryOn
        || kind == AnyCase::OrderOff || kind == AnyCase::OrderOn
        || kind == AnyCase::Mirror || kind == AnyCase::MirrorOn;
    if (any) {
        const bool order = kind == AnyCase::OrderOff || kind == AnyCase::OrderOn;
        const double expected = order ? 0
            : kind == AnyCase::Mirror || kind == AnyCase::MirrorOn ? -1.5 : 1.5;
        if (read.fills.size() != 1 || read.fills[0].id != "turn"
            || read.fills[0].closed != 2
            || read.fills[0].opened != expected
            || read.after != expected) {
            std::fprintf(stderr, "FAIL %s: fills %zu, id %s, closed/opened %g/%g, after %g\n",
                         name, read.fills.size(), read.fills.empty() ? "missing" : read.fills[0].id.c_str(),
                         read.fills.empty() ? na : read.fills[0].closed,
                         read.fills.empty() ? na : read.fills[0].opened, read.after);
            return 1;
        }
        std::fprintf(stderr, "PASS %s\n", name);
        return 0;
    }
    if (kind == AnyCase::Fifo || kind == AnyCase::FifoMirror) {
        if (read.fills.size() != 2 || read.fills[0].id != "__close__b"
            || read.fills[0].closed != 0.5 || read.fills[1].id != "turn"
            || read.fills[1].closed != 1.5
            || read.fills[1].opened != (kind == AnyCase::FifoMirror ? -2 : 2)
            || read.after != (kind == AnyCase::FifoMirror ? -2 : 2)
            || read.closed_entries.empty() || read.closed_entries.front() != "a") {
            std::fprintf(stderr, "FAIL %s: FIFO fills %zu, after %g\n", name, read.fills.size(), read.after);
            return 1;
        }
        std::fprintf(stderr, "PASS %s\n", name);
        return 0;
    }
    return 1;
}

enum class FloorCase { Percent, Explicit };

class FloorRead final : public source::PineStrategyHost {
public:
    explicit FloorRead(FloorCase kind) : kind(kind) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1;
        cfg.pyramiding = 2;
        configure_pine_strategy(cfg);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 0.5);
    }
    void on_source_bar(const Bar&) override {
        if (pine_bar_index() == 0) strategy_entry("seed", false, na, na, 3.5);
        if (pine_bar_index() == 2) {
            if (kind == FloorCase::Percent)
                strategy_close("seed", {}, na, 50);
            else
                strategy_close("seed", {}, 1.75, na);
        }
        if (pine_bar_index() == 4) {
            after = live_position_size();
            strategy_close_all();
        }
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        if (e.interval_open_ms() == start + 3 * period)
            fills.push_back({e.request().label, std::abs(e.closed_units), e.opened_units,
                             e.cursor.point.path_phase == NativePathPhase::Open, e.ordinal});
    }
    FloorCase kind;
    double after = na;
    std::vector<Fill> fills;
};

int floor_row(FloorCase kind, const char* name) {
    FloorRead read(kind);
    const Bar bars[] = {{100, 101, 99, 100, 10, start},
                        {100, 101, 99, 100, 10, start + period},
                        {100, 101, 99, 100, 10, start + 2 * period},
                        {100, 101, 99, 100, 10, start + 3 * period},
                        {100, 101, 99, 100, 10, start + 4 * period}};
    read.run(bars, 5, "15", "15", false);
    if (!read.last_error().empty() || read.fills.size() != 1
        || read.fills[0].closed != 1.5 || read.after != -2) {
        std::fprintf(stderr, "FAIL %s: fills %zu closed %g after %g error %s\n",
                     name, read.fills.size(), read.fills.empty() ? na : read.fills[0].closed,
                     read.after, read.last_error().c_str());
        return 1;
    }
    std::fprintf(stderr, "PASS %s\n", name);
    return 0;
}

enum class Issue1236Case { B, C1, C2, D1, D2, D3 };

class Issue1236Read final : public source::PineStrategyHost {
public:
    explicit Issue1236Read(Issue1236Case kind) : kind(kind) {
        source::PineStrategyConfig cfg;
        cfg.initial_capital = 100000;
        cfg.default_qty_type = kind == Issue1236Case::B
            ? static_cast<int>(QtyType::PERCENT_OF_EQUITY)
            : static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = kind == Issue1236Case::B ? 0.1 : 1;
        if (kind == Issue1236Case::D1) {
            cfg.default_qty_type = static_cast<int>(QtyType::CASH);
            cfg.default_qty_value = 200;
            cfg.slippage = 1;
        }
        cfg.process_orders_on_close = kind == Issue1236Case::B
            || kind == Issue1236Case::C1 || kind == Issue1236Case::C2;
        cfg.calc_on_order_fills = true;
        cfg.close_entries_rule_any = kind == Issue1236Case::B;
        cfg.pyramiding = kind == Issue1236Case::B ? 1 : 2;
        cfg.margin_long = cfg.margin_short = 100;
        configure_pine_strategy(cfg);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 0.5);
    }
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar != last_bar) {
            last_bar = bar;
            evaluations = 0;
        }
        if (bar == last_bar && kind != Issue1236Case::D1 && evaluations != 0) return;
        ++evaluations;
        ++first_calculations;
        remember_position(bar, live_position_size());
        if (kind == Issue1236Case::B) {
            if (bar == 1) strategy_order("A", false, 0.5);
            if (bar == 3) {
                strategy_order("S", false, 2);
                strategy_entry("L", true, 50, na);
            }
            if (bar == 5) {
                strategy_close("S");
                strategy_entry("S", true);
            }
            if (bar == 6) {
                strategy_order("S", true, 2);
                strategy_close("S", {}, na, 50);
            }
            if (bar == 7) {
                strategy_cancel("L");
                strategy_close_all();
            }
            return;
        }
        if (kind == Issue1236Case::C1 || kind == Issue1236Case::C2) {
            if (bar == 1) strategy_entry("L", false);
            if (bar == 2) {
                strategy_close("L", {}, na, 50);
                strategy_entry("A", true, 99, na);
            }
            if (bar == 3) {
                strategy_entry("S", false, 150, na);
                strategy_close("L");
            }
            if (bar == 7) {
                strategy_cancel("A");
                strategy_cancel("S");
                strategy_close_all();
            }
            return;
        }
        if (kind == Issue1236Case::D1) {
            if (bar == 1) strategy_entry("L", true);
            if (bar == 3) strategy_entry("S", true, na, na, 1);
            if (bar == 4 && evaluations == 1) {
                strategy_close("S");
                strategy_entry("L", false, na, na, 1);
            }
            if (bar == 4 && evaluations == 2) strategy_exit("Y", "S", 1000, 1);
            if (bar == 7) strategy_close_all();
        } else if (kind == Issue1236Case::D2) {
            if (bar == 1) strategy_entry("L2", true);
            if (bar == 2) strategy_close("L2", {}, 0.5);
            if (bar == 3) strategy_entry("S", false);
            if (bar == 6) strategy_close_all();
        } else {
            if (bar == 1) strategy_entry("L", true, na, na, 2);
            if (bar == 2) {
                strategy_close("L", {}, 1);
                strategy_exit("X_A", "L", 1000, 1, na, na, na, 1);
                strategy_exit("X_B", "L", 1000, 1, na, na, na, 1);
            }
            if (bar == 3) {
                strategy_exit("X_A", "L", 1000, 1, na, na, na, 1);
                strategy_exit("X_B", "L", 1000, 1, na, na, na, 1);
            }
            if (bar == 4) {
                strategy_entry("L2", true, na, na, 1);
                strategy_close("L", {}, 1);
                strategy_entry("S", false, na, na, 2);
            }
            if (bar == 5) {
                strategy_exit("X_A", "S", 1000, 1, na, na, na, 1);
                strategy_exit("X_B", "S", 1000, 1, na, na, na, 1);
            }
            if (bar == 7) strategy_close_all();
        }
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        const int bar = static_cast<int>((e.interval_open_ms() - start) / period);
        fills.push_back({e.request().label, std::abs(e.closed_units), e.opened_units,
                         e.cursor.point.path_phase == NativePathPhase::Open, e.ordinal,
                         bar, e.cursor.point.path_phase});
        remember_position(bar, live_position_size());
    }
    void remember_position(int bar, double value) {
        for (auto& row : positions) {
            if (row.first == bar) {
                row.second = value;
                return;
            }
        }
        positions.push_back({bar, value});
    }
    Issue1236Case kind;
    int last_bar = -1, evaluations = 0, first_calculations = 0;
    std::vector<Fill> fills;
    std::vector<std::pair<int, double>> positions;
};

int issue1236_row(Issue1236Case kind, const char* name, bool magnified) {
    Issue1236Read read(kind);
    std::vector<Bar> bars;
    for (int i = 0; i < 9; ++i) {
        double low = 99;
        if ((kind == Issue1236Case::C2) && i == 3) low = 100;
        if ((kind == Issue1236Case::C2) && i == 4) low = 99;
        const int slices = magnified ? 3 : 1;
        for (int j = 0; j < slices; ++j)
            bars.push_back({100, 101, low, 100, 1000,
                            start + i * period + j * period / slices});
    }
    read.run(bars.data(), static_cast<int>(bars.size()), magnified ? "5" : "15", "15", magnified);
    if (!read.last_error().empty() || read.first_calculations < 8 || read.fills.empty()) {
        std::fprintf(stderr, "NOT COMPARED %s: calculations %d/8, fills %zu, error %s\n",
                     name, read.first_calculations, read.fills.size(), read.last_error().c_str());
        return 1;
    }
    bool waits_for_1231 = false;
    for (const auto& fill : read.fills) {
        const bool expected_open = kind == Issue1236Case::D1
            || kind == Issue1236Case::D2 || kind == Issue1236Case::D3;
        const bool phase_bad = expected_open
            ? fill.phase != NativePathPhase::Open : fill.phase != NativePathPhase::Close;
        if (fill.id.empty() || !std::isfinite(fill.closed) || !std::isfinite(fill.opened)
            || fill.bar < 0) {
            std::fprintf(stderr, "FAIL %s: fill %s closed/opened %g/%g bar %d phase %d\n",
                         name, fill.id.c_str(), fill.closed, fill.opened, fill.bar,
                         static_cast<int>(fill.phase));
            return 1;
        }
        if (phase_bad) {
            if (!expected_open) {
                std::fprintf(stderr, "FAIL %s: fill %s at bar %d phase %d expected closing point\n",
                             name, fill.id.c_str(), fill.bar, static_cast<int>(fill.phase));
                return 1;
            }
            std::fprintf(stderr, "NOT COMPARED %s: fill %s at bar %d waits for #1231; phase %d expected %d\n",
                         name, fill.id.c_str(), fill.bar, static_cast<int>(fill.phase),
                         static_cast<int>(NativePathPhase::Open));
            waits_for_1231 = true;
            continue;
        }
        const bool label_allowed = kind == Issue1236Case::B
            ? (fill.id == "A" || fill.id == "S" || fill.id == "__close__S")
            : kind == Issue1236Case::C1 || kind == Issue1236Case::C2
            ? (fill.id == "L" || fill.id == "A" || fill.id == "S"
               || fill.id == "__close__L")
            : (fill.id == "L" || fill.id == "L2" || fill.id == "S"
               || fill.id == "Y" || fill.id == "X_A" || fill.id == "X_B"
               || fill.id == "__close__" || fill.id == "__close__L");
        if (!label_allowed) {
            std::fprintf(stderr, "FAIL %s: unexpected label %s at bar %d\n",
                         name, fill.id.c_str(), fill.bar);
            return 1;
        }
        if (kind == Issue1236Case::B) {
            const bool expected = (fill.bar == 1 && fill.id == "A"
                    && fill.closed == 0 && fill.opened == -0.5)
                || (fill.bar == 3 && fill.id == "S"
                    && fill.closed == 0 && fill.opened == -2)
                || (fill.bar == 5 && fill.id == "__close__S"
                    && fill.closed == 2 && fill.opened == 0)
                || (fill.bar == 5 && fill.id == "S"
                    && fill.closed == 0.5 && fill.opened == 1)
                || (fill.bar == 6 && fill.id == "S"
                    && fill.closed == 0 && fill.opened == 2)
                || (fill.bar == 6 && fill.id == "__close__S"
                    && fill.closed == 1.5 && fill.opened == 0);
            if (!expected) {
                std::fprintf(stderr, "FAIL %s: unexpected fill %s closed/opened %g/%g at bar %d\n",
                             name, fill.id.c_str(), fill.closed, fill.opened, fill.bar);
                return 1;
            }
        }
    }
    if (waits_for_1231) return 1;
    const std::vector<std::pair<int, double>> expected_positions = kind == Issue1236Case::B
        ? std::vector<std::pair<int, double>>{{1, -.5}, {3, -2.5}, {5, 1}, {6, 1.5}, {7, 0}}
        : kind == Issue1236Case::C1
        ? std::vector<std::pair<int, double>>{{1, -1}, {2, -.5}, {3, 1}, {4, 1}, {7, 0}}
        : kind == Issue1236Case::C2
        ? std::vector<std::pair<int, double>>{{1, -1}, {2, -.5}, {3, 0}, {4, 1.5}, {7, 0}}
        : kind == Issue1236Case::D1
        ? std::vector<std::pair<int, double>>{{1, 2}, {3, 3}, {4, -1}, {7, 0}}
        : kind == Issue1236Case::D2
        ? std::vector<std::pair<int, double>>{{1, 1}, {2, .5}, {3, -1}, {6, 0}}
        : std::vector<std::pair<int, double>>{{1, 2}, {2, 1}, {3, 1}, {4, 1}, {5, -1}, {7, 0}};
    for (const auto& expected : expected_positions) {
        const int bar = expected.first;
        const auto found = std::find_if(read.positions.begin(), read.positions.end(),
            [&](const auto& row) { return row.first == bar; });
        if (found == read.positions.end() || !std::isfinite(found->second)) {
            std::fprintf(stderr, "NOT COMPARED %s: position after bar %d is absent\n", name, bar);
            return 1;
        }
        if (std::abs(found->second - expected.second) > 1e-9) {
            std::fprintf(stderr, "FAIL %s: position after bar %d actual %g expected %g\n",
                         name, bar, found->second, expected.second);
            return 1;
        }
    }
    std::fprintf(stderr, "PASS %s\n", name);
    return 0;
}

class MarketFillBarRead final : public source::PineStrategyHost {
public:
    MarketFillBarRead() {
        // Use the final C1 host's strategy settings through the fixture accessor.
        const Issue1236Read c1(Issue1236Case::C1);
        const source::PineStrategyConfig& (PineStrategyHost::*config)() const noexcept =
            &MarketFillBarRead::fixture_configuration;
        configure_pine_strategy((c1.*config)());
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 0.5);
    }
    void on_source_bar(const Bar& bar) override {
        const int index = pine_bar_index();
        if (calls.empty() || calls.back().first != index) ++first_calculations;
        calls.emplace_back(index, static_cast<int>((bar.timestamp - start) / period));
        if (index == 2 && placement_bar < 0) {
            placement_bar = index;
            strategy_entry("P", true);
        }
        if (index == 7 && !close_called) {
            close_called = true;
            strategy_close_all();
        }
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        if (e.request().label != "P") return;
        const int bar = static_cast<int>((e.interval_open_ms() - start) / period);
        fills.push_back({bar, e.cursor.point.path_phase});
    }
    struct FillPoint { int bar; NativePathPhase phase; };
    int placement_bar = -1, first_calculations = 0;
    bool close_called = false;
    std::vector<FillPoint> fills;
    std::vector<std::pair<int, int>> calls;
};

int market_fill_bar(const char* name, const char* data_timeframe, bool magnified) {
    MarketFillBarRead read;
    std::vector<Bar> bars;
    const int slices = magnified ? 3 : 1;
    for (int i = 0; i < 9; ++i) {
        for (int j = 0; j < slices; ++j)
            bars.push_back({100, 101, 99, 100, 1000,
                            start + i * period + j * period / slices});
    }
    read.run(bars.data(), static_cast<int>(bars.size()), data_timeframe, "15", magnified);
    const bool comparable = read.last_error().empty() && read.first_calculations >= 8
        && read.placement_bar == 2 && read.close_called && read.fills.size() == 1;
    if (comparable && read.fills.front().bar == 2
        && read.fills.front().phase == NativePathPhase::Close) {
        std::fprintf(stderr, "PASS %s\n", name);
        return 0;
    }
    std::fprintf(stderr, "FAIL %s: ", name);
    if (!comparable) {
        std::fprintf(stderr, "NOT COMPARED: first calculations %d expected at least 8, "
                     "close called %d expected 1, P fills %zu expected 1, error '%s' expected ''; ",
                     read.first_calculations, int(read.close_called), read.fills.size(),
                     read.last_error().c_str());
    }
    std::fprintf(stderr, "placement bar %d expected 2; P fill bar/phase:", read.placement_bar);
    if (read.fills.empty()) std::fputs(" absent", stderr);
    for (const auto& fill : read.fills)
        std::fprintf(stderr, " %d/%d", fill.bar, static_cast<int>(fill.phase));
    std::fprintf(stderr, " expected 2/%d (Close); on_source_bar calls %zu (pine_bar_index/open period):",
                 static_cast<int>(NativePathPhase::Close), read.calls.size());
    for (const auto& call : read.calls) std::fprintf(stderr, " %d/%d", call.first, call.second);
    std::fputc('\n', stderr);
    return 1;
}

enum class Issue1138Case { C1a, C2, C1, C0, F2, Fe0, Fe1, Fm };

class Issue1138Read final : public source::PineStrategyHost {
public:
    explicit Issue1138Read(Issue1138Case kind) : kind(kind) {
        source::PineStrategyConfig cfg;
        cfg.default_qty_type = static_cast<int>(QtyType::FIXED);
        cfg.default_qty_value = 1;
        cfg.pyramiding = 1;
        cfg.process_orders_on_close = false;
        cfg.calc_on_order_fills = false;
        cfg.close_entries_rule_any = false;
        configure_pine_strategy(cfg);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(1);
    }
    void on_source_bar(const Bar&) override {
        const int bar = pine_bar_index();
        if (bar == 0) {
            strategy_entry("base", true);
            if (kind == Issue1138Case::Fe0)
                strategy_entry("turn", false, 150, na);
        }
        if (bar == 1 && kind == Issue1138Case::Fe1)
            strategy_entry("turn", false, 150, na);
        if (bar == 2) {
            if (kind == Issue1138Case::F2)
                strategy_entry("turn", false, 150, na);
            if (kind == Issue1138Case::Fm)
                strategy_entry("turn", false);
        }
        if (bar == 5) {
            if (kind == Issue1138Case::C1a) {
                strategy_close("base");
                strategy_cancel("bx");
                strategy_entry("turn", false);
            } else if (kind == Issue1138Case::C2) {
                strategy_cancel("bx");
                strategy_close("base");
                strategy_cancel("bx");
                strategy_entry("turn", false);
            } else if (kind == Issue1138Case::C1) {
                strategy_cancel("bx");
                strategy_close("base");
                strategy_entry("turn", false);
            } else if (kind == Issue1138Case::C0) {
                strategy_close("base");
                strategy_entry("turn", false);
            }
        }
        if (bar == 1) strategy_exit("bx", "base", 1000, 0);
        if (bar == 9) {
            strategy_cancel("turn");
            strategy_close_all();
        }
    }
    void on_native_applied_event(const native_order::ExecutionAppliedEvent& e,
                                 const NativeDecisionContext&) override {
        fills.push_back({e.request().label, std::abs(e.closed_units), e.opened_units,
                         e.cursor.point.path_phase == NativePathPhase::Open, e.ordinal});
    }
    Issue1138Case kind;
    std::vector<Fill> fills;
};

int issue1138_row(Issue1138Case kind, const char* name) {
    Issue1138Read read(kind);
    std::vector<Bar> bars;
    for (int i = 0; i < 10; ++i) {
        const double high = i == 6 ? 151 : 101;
        bars.push_back({100, high, 99, 100, 1000, start + i * period});
    }
    read.run(bars.data(), static_cast<int>(bars.size()), "15", "15", false);
    const double opened = kind == Issue1138Case::C1a ? -2 : -1;
    const auto turn = std::find_if(read.fills.begin(), read.fills.end(),
        [](const Fill& fill) { return fill.id == "turn"; });
    if (turn == read.fills.end()) {
        std::fprintf(stderr, "NOT COMPARED %s: turn fill absent, error %s\n",
                     name, read.last_error().c_str());
        return 1;
    }
    if (kind <= Issue1138Case::C0
        && (turn->closed != 0 || turn->opened != opened)) {
        std::fprintf(stderr, "FAIL %s: turn closed/opened %g/%g expected 0/%g\n",
                     name, turn->closed, turn->opened, opened);
        return 1;
    }
    if (kind >= Issue1138Case::F2 && (turn->closed != 1 || turn->opened != -1)) {
        std::fprintf(stderr, "FAIL %s: turn closed/opened %g/%g expected 1/-1\n",
                     name, turn->closed, turn->opened);
        return 1;
    }
    std::fprintf(stderr, "PASS %s\n", name);
    return 0;
}
} // namespace

int main() {
    const Row rows[] = {
        {"r2o", Shape::RawSell, 0}, {"r2oc", Shape::RawBuy, 0}, {"r2e", Shape::FlatEntries, 0},
        {"paired before cancel", Shape::CancelEarlier, 0, Leg::None, 2},
        {"paired before resize", Shape::ResizeEarlier, 0, Leg::None, 2},
        {"called after cancel", Shape::AfterCancel, 0, Leg::None, 2},
        {"raw between entries", Shape::RawBetween, 0, Leg::None, 2},
        {"w25s", Shape::SameFirst, -1, Leg::Gap}, {"w25sb", Shape::SameFirst, -1, Leg::Through},
        {"w25l", Shape::SameFirst, 1, Leg::Gap}, {"w25lb", Shape::SameFirst, 1, Leg::Through},
        {"n25l", Shape::OppositeFirst, 1, Leg::ClearThrough}, {"g25l/not reached", Shape::OppositeFirst, 1, Leg::Near},
        {"n25s", Shape::OppositeFirst, -1, Leg::Through}, {"g25s", Shape::OppositeFirst, -1, Leg::Gap},
        {"t7l2", Shape::ReturnClose, 1, Leg::None, 2}, {"t7l1", Shape::ReturnClose, 1},
        {"short return, cap two", Shape::ReturnClose, -1, Leg::None, 2},
        {"short return, cap one", Shape::ReturnClose, -1},
        {"short no return", Shape::SpentClose, -1}, {"long no return", Shape::SpentClose, 1},
        {"short unreached resting stop", Shape::SpentClose, -1, Leg::Unreached},
        {"long unreached resting stop", Shape::SpentClose, 1, Leg::Unreached},
        {"short unreached resting stop, cap two", Shape::SpentClose, -1, Leg::Unreached, 2},
        {"long unreached resting stop, cap two", Shape::SpentClose, 1, Leg::Unreached, 2},
        {"g25c", Shape::OppositeFirst, -1, Leg::Distant}, {"o25s", Shape::OppositeFirst, -1, Leg::AfterGap},
        {"o25b", Shape::OppositeFirst, -1, Leg::AfterThrough}, {"g25l/reached", Shape::OppositeFirst, 1, Leg::Gap},
        {"a-off", Shape::Single, 1}, {"b-off", Shape::Twice, 1}, {"c", Shape::WithStop, 1},
        {"short single turn", Shape::Single, -1}, {"short double turn", Shape::Twice, -1},
        {"d", Shape::CloseFirst, 1}, {"od", Shape::Near, 0}, {"oa", Shape::Group, 0, Leg::None, 2},
        {"ob", Shape::CloseGroup, 1, Leg::None, 2}, {"oc", Shape::CancelNear, 0, Leg::None, 2},
    };
    struct RowCounts {
        int compared = 0;
        int failed = 0;

        void operator+=(int result) {
            ++compared;
            failed += result != 0;
        }

        explicit operator bool() const { return failed != 0; }
    } failures;
    failures += cancel_life(true);
    failures += cancel_life(false);
    failures += extra_calls(BookCase::LiveTurn, "live amendment beside resting orders");
    failures += extra_calls(BookCase::EmptyReturn, "empty return beside another entry");
    failures += extra_calls(BookCase::NamedReturn, "named return with a fourth call");
    failures += extra_calls(BookCase::QueuedTurn, "queued amendment beside resting orders");
    failures += extra_calls(BookCase::MirrorTurn, "short mirror call with resting orders");
    failures += extra_calls(BookCase::NarrowTurn, "default turn call keeps its own path");
    failures += extra_calls(BookCase::ClosingPrint, "process-on-close count gate");
    failures += extra_calls(BookCase::ShortReopen, "short reopen with five slots");
    failures += extra_calls(BookCase::MoreReopens, "two short reopens before the turn");
    // close_entries_rule ANY; calc_on_order_fills off; strategy.entry shorts;
    // A partial close is absorbed by the long reversal, which opens the fixed
    // entry amount less the partial amount; measured on TradingView with owned scripts (2026-12-04)
    failures += any_reversal(AnyCase::EntryOff, "ANY entry shorts, fill calculation off");
    // close_entries_rule ANY; calc_on_order_fills on; strategy.entry shorts;
    // The same partial-close rule applies through the fill callback path; measured on TradingView with owned scripts (2026-12-04)
    failures += any_reversal(AnyCase::EntryOn, "ANY entry shorts, fill calculation on");
    // close_entries_rule ANY; calc_on_order_fills off; strategy.order shorts;
    // strategy.order "turn" long 2 against short 2 closes both, opens nothing and leaves the position flat;
    // the 50% close of "b" never fills; measured on TradingView with owned scripts (2026-12-04)
    failures += any_reversal(AnyCase::OrderOff, "ANY order shorts, fill calculation off");
    // close_entries_rule ANY; calc_on_order_fills on; strategy.order shorts;
    // Through the fill callback path too, strategy.order "turn" long 2 against short 2 closes both, opens nothing and
    // leaves the position flat; the 50% close of "b" never fills; measured on TradingView with owned scripts (2026-12-04)
    failures += any_reversal(AnyCase::OrderOn, "ANY order shorts, fill calculation on");
    // close_entries_rule FIFO; calc_on_order_fills off; strategy.entry shorts;
    // FIFO keeps the partial close as its own fill and the reversal keeps its full size; measured on TradingView with owned scripts (2026-12-04)
    failures += any_reversal(AnyCase::Fifo, "FIFO partial close control");
    // close_entries_rule ANY; calc_on_order_fills off; long mirror direction;
    // The partial close is absorbed by the short reversal, which opens the fixed amount less the partial amount; measured on TradingView with owned scripts (2026-12-04)
    failures += any_reversal(AnyCase::Mirror, "ANY mirror direction control");
    // close_entries_rule ANY; calc_on_order_fills on; long mirror direction;
    // The partial close is absorbed by the short reversal through the fill callback; measured on TradingView with owned scripts (2026-12-04)
    failures += any_reversal(AnyCase::MirrorOn, "ANY mirror callback control");
    // close_entries_rule FIFO; calc_on_order_fills off; long mirror direction;
    // FIFO closes the oldest lot first, then the reversal opens its full amount; measured on TradingView with owned scripts (2026-12-04)
    failures += any_reversal(AnyCase::FifoMirror, "FIFO mirror control");
    // strategy.close qty_percent on an odd step count, step is 0.5; the partial close is floored to the step; measured on TradingView with owned scripts (2026-12-03)
    failures += floor_row(FloorCase::Percent, "percent close floors to step");
    // strategy.close qty off the step grid, step is 0.5; the partial close is floored to the step; measured on TradingView with owned scripts (2026-12-03)
    failures += floor_row(FloorCase::Explicit, "explicit close floors to step");
    // ANY reused id, closing print and fill recalculations; bar magnifier off; measured on TradingView with owned scripts (2026-12-03)
    failures += issue1236_row(Issue1236Case::B, "1236 B", false);
    // ANY reused id, closing print and fill recalculations; bar magnifier on; measured on TradingView with owned scripts (2026-12-03)
    failures += issue1236_row(Issue1236Case::B, "1236 B magnified", true);
    // FIFO late reversal, closing print and fill recalculations, limit reached on bar 3; measured on TradingView with owned scripts (2026-12-03)
    failures += issue1236_row(Issue1236Case::C1, "1236 C1", false);
    // FIFO late reversal, closing print and fill recalculations, limit reached on bar 3; measured on TradingView with owned scripts (2026-12-03)
    failures += issue1236_row(Issue1236Case::C1, "1236 C1 magnified", true);
    // FIFO late reversal, closing print and fill recalculations, limit reached on bar 4; measured on TradingView with owned scripts (2026-12-03)
    failures += issue1236_row(Issue1236Case::C2, "1236 C2", false);
    // FIFO late reversal, closing print and fill recalculations, limit reached on bar 4; measured on TradingView with owned scripts (2026-12-03)
    failures += issue1236_row(Issue1236Case::C2, "1236 C2 magnified", true);
    failures += market_fill_bar("market fill bar", "15", false);
    failures += market_fill_bar("market fill bar magnified 5", "5", true);
    // Part of #1138; close then cancel then opposite entry, measured on TradingView with owned scripts (2026-12-03).
    failures += issue1138_row(Issue1138Case::C1a, "1138 c1a");
    // Part of #1138; cancel then close then cancel then opposite entry, measured on TradingView with owned scripts (2026-12-03).
    failures += issue1138_row(Issue1138Case::C2, "1138 c2");
    // Part of #1138; cancel then close then opposite entry, measured on TradingView with owned scripts (2026-12-03).
    failures += issue1138_row(Issue1138Case::C1, "1138 c1");
    // Part of #1138; close then opposite entry, measured on TradingView with owned scripts (2026-12-03).
    failures += issue1138_row(Issue1138Case::C0, "1138 c0");
    // Part of #1138; resting limit turn from cycle bar 2, measured on TradingView with owned scripts (2026-12-03).
    failures += issue1138_row(Issue1138Case::F2, "1138 f2");
    // Part of #1138; flat placement before the base fill, measured on TradingView with owned scripts (2026-12-03).
    failures += issue1138_row(Issue1138Case::Fe0, "1138 fe0");
    // Part of #1138; placement on the base fill bar, measured on TradingView with owned scripts (2026-12-03).
    failures += issue1138_row(Issue1138Case::Fe1, "1138 fe1");
    // Part of #1138; market control, measured on TradingView with owned scripts (2026-12-03).
    failures += issue1138_row(Issue1138Case::Fm, "1138 fm");
    for (const auto& row : rows) {
        const bool closes = one_turn(row.shape) || close_after_entries(row.shape) || row.shape == Shape::CloseGroup;
        for (int route = 0; route <= int(closes); ++route)
            for (int magnified = 0; magnified <= int(one_turn(row.shape)); ++magnified)
                failures += compare(row, route != 0, magnified != 0);
    }
    std::fprintf(stderr, "rows compared %d, failed %d\n", failures.compared, failures.failed);
    return failures ? 1 : 0;
}
