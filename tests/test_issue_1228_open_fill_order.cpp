#include <pineforge/bar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr double na = std::numeric_limits<double>::quiet_NaN();
constexpr std::int64_t start = 90000000, period = 900000;

enum class Shape { RawSell, RawBuy, FlatEntries, SameFirst, OppositeFirst, ReturnClose,
                   Single, Twice, WithStop, CloseFirst, Near, Group, CloseGroup, CancelNear };
enum class Leg { None, Distant, Near, ClearThrough, Gap, Through, AfterGap, AfterThrough };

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
double fixed_units(Shape s) { return s == Shape::ReturnClose ? 32 : 1; }

struct Fill { std::string id; double closed, opened; bool at_open; std::uint64_t ordinal = 0; };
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
        cfg.commission_value = row.shape == Shape::ReturnClose ? 0.25 : 0;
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
        } else if (row.shape == Shape::RawSell || row.shape == Shape::RawBuy) {
            const bool buy = row.shape == Shape::RawBuy;
            strategy_order(buy ? "L" : "S", buy, na);
            strategy_order(buy ? "S" : "L", !buy, na);
        } else if (row.shape == Shape::ReturnClose) {
            entry(false);
            strategy_entry("T", true);
            flatten();
        } else if (one_turn(row.shape)) {
            if (row.shape == Shape::CloseFirst) flatten();
            strategy_entry(row.shape == Shape::WithStop ? "B" : "turn", false);
            if (row.shape == Shape::Twice) strategy_entry("turn", false);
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
            strategy_entry(one_turn(row.shape) ? "base" : row.seed > 0 ? "L" : "S", row.seed > 0);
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
    bool comment, watching = false, other_bar = false;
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
        fills = {{"T", 0, own * 2, true}, {"S", seed + own, 0, true}, {ca, own, 0, true}};
        portions = {{"L", "S", true, seed, 1}, {"T", "S", true, own, 3},
                    {"T", ca, true, own, 3}};
        break;
    case Shape::Single: case Shape::Twice: case Shape::WithStop: case Shape::CloseFirst: {
        const std::string id = row.shape == Shape::WithStop ? "B" : "turn";
        position = row.shape == Shape::Twice ? 0 : -own;
        if (row.shape == Shape::CloseFirst) {
            fills.push_back({ca, seed, 0, true});
            fills.push_back({id, 0, -own, true});
        } else fills.push_back({id, seed, position, true});
        portions.push_back({"base", row.shape == Shape::CloseFirst ? ca : id, true, seed, 1});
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
    return 0;
}
} // namespace

int main() {
    const Row rows[] = {
        {"r2o", Shape::RawSell, 0}, {"r2oc", Shape::RawBuy, 0}, {"r2e", Shape::FlatEntries, 0},
        {"w25s", Shape::SameFirst, -1, Leg::Gap}, {"w25sb", Shape::SameFirst, -1, Leg::Through},
        {"w25l", Shape::SameFirst, 1, Leg::Gap}, {"w25lb", Shape::SameFirst, 1, Leg::Through},
        {"n25l", Shape::OppositeFirst, 1, Leg::ClearThrough}, {"g25l/not reached", Shape::OppositeFirst, 1, Leg::Near},
        {"n25s", Shape::OppositeFirst, -1, Leg::Through}, {"g25s", Shape::OppositeFirst, -1, Leg::Gap},
        {"t7l2", Shape::ReturnClose, 1, Leg::None, 2}, {"t7l1", Shape::ReturnClose, 1},
        {"g25c", Shape::OppositeFirst, -1, Leg::Distant}, {"o25s", Shape::OppositeFirst, -1, Leg::AfterGap},
        {"o25b", Shape::OppositeFirst, -1, Leg::AfterThrough}, {"g25l/reached", Shape::OppositeFirst, 1, Leg::Gap},
        {"a-off", Shape::Single, 1}, {"b-off", Shape::Twice, 1}, {"c", Shape::WithStop, 1},
        {"d", Shape::CloseFirst, 1}, {"od", Shape::Near, 0}, {"oa", Shape::Group, 0, Leg::None, 2},
        {"ob", Shape::CloseGroup, 1, Leg::None, 2}, {"oc", Shape::CancelNear, 0, Leg::None, 2},
    };
    int failures = 0;
    for (const auto& row : rows) {
        const bool closes = one_turn(row.shape) || row.shape == Shape::ReturnClose || row.shape == Shape::CloseGroup;
        for (int route = 0; route <= int(closes); ++route)
            for (int magnified = 0; magnified <= int(one_turn(row.shape)); ++magnified)
                failures += compare(row, route != 0, magnified != 0);
    }
    return failures ? 1 : 0;
}
