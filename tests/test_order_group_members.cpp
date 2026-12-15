#include "entry_amount_fixture.hpp"

#include <orders/call.hpp>

#include <iostream>
#include <vector>

namespace {
using namespace entry_amount;
constexpr double price = 76;
constexpr int cancel = 1, reduce = 2;
enum class Call { Order, Entry, OrderThenEntry, EntryThenOrder };
enum class Action { WithdrawNow, WithdrawLater, MoveOut, MoveIn, RepeatBoth, StartOver, None };
enum class Level { Market, Near, Middle, Far, OppositeStop, OppositeLimit, FarOppositeLimit };

struct Leg {
    const char* id;
    int closed, opened, bar;
};

struct Row {
    const char* name;
    Call call;
    int group_a, group_b;
    Level a, b;
    Action action;
    std::vector<Leg> fills;
    int position;
};

// The prices and signed units below are mirrored for a sell.
const Row rows[] = {
    // Measured on TradingView (2026-12-13): withdrawing a stop on submission takes both stops away.
    {"withdraw now", Call::Order, cancel, cancel, Level::Far, Level::Near,
     Action::WithdrawNow, {}, 0},
    // Measured on TradingView (2026-12-13): withdrawing it a bar later still takes both away.
    {"withdraw later", Call::Order, cancel, cancel, Level::Far, Level::Near,
     Action::WithdrawLater, {}, 0},
    // Measured on TradingView (2026-12-13): a withdrawal leaves the other reduce member whole.
    {"withdraw reduce", Call::Order, reduce, reduce, Level::Far, Level::Near,
     Action::WithdrawLater, {{"B", 0, 11, 4}}, 11},
    // Measured on TradingView (2026-12-13): withdrawing a market order leaves the stop whole.
    {"withdraw market", Call::Order, cancel, cancel, Level::Market, Level::Far,
     Action::WithdrawNow, {{"B", 0, 11, 6}}, 11},
    // Measured on TradingView (2026-12-13): the stop removes the larger opposite limit beyond it.
    {"opposite limit", Call::Order, reduce, reduce, Level::Near, Level::OppositeLimit,
     Action::None, {{"A", 0, 4, 4}}, 4},
    // Measured on TradingView (2026-12-13): the farther opposite limit also never trades.
    {"far opposite limit", Call::Order, reduce, reduce, Level::Near, Level::FarOppositeLimit,
     Action::None, {{"A", 0, 4, 4}}, 4},
    // Measured on TradingView (2026-12-13): moving the near stop past its peer lets the peer win.
    {"move beyond peer", Call::Order, cancel, cancel, Level::Near, Level::Middle,
     Action::MoveOut, {{"B", 0, 11, 5}}, 11},
    // Measured on TradingView (2026-12-13): after both stops are sent again the first cancels the other.
    {"repeat cancel", Call::Order, cancel, cancel, Level::Near, Level::OppositeStop,
     Action::RepeatBoth, {{"A", 0, 4, 4}}, 4},
    // Measured on TradingView (2026-12-13): the opposite stop also goes in a reduce group.
    {"repeat reduce", Call::Order, reduce, reduce, Level::Near, Level::OppositeStop,
     Action::RepeatBoth, {{"A", 0, 4, 4}}, 4},
    // Measured on TradingView (2026-12-13): the revised stop's fill comes off the farther stop.
    {"move nearer", Call::Order, reduce, reduce, Level::Middle, Level::Far,
     Action::MoveIn, {{"A", 0, 4, 4}, {"B", 0, 7, 6}}, 11},
    // Measured on TradingView (2026-12-13): a cancel fill leaves a namesake reduce member whole.
    {"cancel then reduce", Call::Order, cancel, reduce, Level::Near, Level::Far,
     Action::None, {{"A", 0, 4, 4}, {"B", 0, 11, 6}}, 15},
    // Measured on TradingView (2026-12-13): a reduce fill leaves a namesake cancel member whole.
    {"reduce then cancel", Call::Order, reduce, cancel, Level::Near, Level::Far,
     Action::None, {{"A", 0, 4, 4}, {"B", 0, 11, 6}}, 15},
    // Measured on TradingView (2026-12-13): after cancel_all the new cancel member trades in full.
    {"restart cancel", Call::Order, cancel, cancel, Level::Middle, Level::Far,
     Action::StartOver, {{"B", 0, 11, 5}}, 11},
    // Measured on TradingView (2026-12-13): after cancel_all the new reduce member trades in full.
    {"restart reduce", Call::Order, reduce, reduce, Level::Middle, Level::Far,
     Action::StartOver, {{"B", 0, 11, 5}}, 11},
    // Measured on TradingView (2026-12-13): withdrawing a stop entry on submission takes both away.
    {"entry withdraw now", Call::Entry, cancel, cancel, Level::Far, Level::Near,
     Action::WithdrawNow, {}, 0},
    // Measured on TradingView (2026-12-13): withdrawing the farther entry a bar later takes both away.
    {"entry withdraw later", Call::Entry, cancel, cancel, Level::Far, Level::Near,
     Action::WithdrawLater, {}, 0},
    // Measured on TradingView (2026-12-13): withdrawing the nearer entry a bar later does so too.
    {"entry withdraw nearer", Call::Entry, cancel, cancel, Level::Near, Level::Far,
     Action::WithdrawLater, {}, 0},
    // Measured on TradingView (2026-12-13): a withdrawal leaves the other reduce entry whole.
    {"entry withdraw reduce", Call::Entry, reduce, reduce, Level::Far, Level::Near,
     Action::WithdrawLater, {{"B", 0, 11, 4}}, 11},
    // Measured on TradingView (2026-12-13): moving the near entry past its peer lets the peer win.
    {"entry beyond peer", Call::Entry, cancel, cancel, Level::Near, Level::Middle,
     Action::MoveOut, {{"B", 0, 11, 5}}, 11},
    // Measured on TradingView (2026-12-13): withdrawing the order takes the entry away.
    {"order takes entry", Call::OrderThenEntry, cancel, cancel, Level::Far, Level::Near,
     Action::WithdrawLater, {}, 0},
    // Measured on TradingView (2026-12-13): withdrawing the entry takes the order away.
    {"entry takes order", Call::EntryThenOrder, cancel, cancel, Level::Far, Level::Near,
     Action::WithdrawLater, {}, 0},
    // Derived, not measured for entries. Measured on TradingView (2026-12-13): only the plain stop fills.
    {"entry opposite limit", Call::Entry, reduce, reduce, Level::Near, Level::OppositeLimit,
     Action::None, {{"A", 0, 4, 4}}, 4},
};

class Book final : public Host {
public:
    Book(const Row& row, int side) : Host(Amount::Fixed), row_(row), side_(side) {}

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 1 || (last_bar == 2 && row_.action == Action::RepeatBoth)) {
            send("A", 4, row_.a, row_.group_a);
            send("B", 11, row_.b, row_.group_b);
            if (row_.action == Action::WithdrawNow) strategy_cancel("A");
        } else if (last_bar == 2) {
            if (row_.action == Action::WithdrawLater) strategy_cancel("A");
            if (row_.action == Action::MoveOut) send("A", 4, Level::Far, row_.group_a);
            if (row_.action == Action::MoveIn) send("A", 4, Level::Near, row_.group_a);
            if (row_.action == Action::StartOver) strategy_cancel_all();
        } else if (last_bar == 3 && row_.action == Action::StartOver) {
            send("B", 11, Level::Middle, row_.group_b);
        }
    }

    bool check() {
        // Start each bar inside both stops. Cross each level in turn, then visit the other side.
        const auto reach = [&](int index, int distance) {
            const double end = price + side_ * distance;
            return bar(index, price, end > price ? end : price, end < price ? end : price, price);
        };
        const bool done = completed({flat(0, price), flat(1, price), flat(2, price), flat(3, price),
                                     reach(4, 3), reach(5, 5), reach(6, 9), reach(7, -9)});
        const bool ready = done && last_run_status() == 0;
        const bool aligned = fills.size() == row_.fills.size();
        bool ok = ready && aligned && live_position_size() == side_ * row_.position;
        if (ready && aligned) {
            for (std::size_t i = 0; i < fills.size(); ++i) {
                const auto& got = fills[i];
                const auto& want = row_.fills[i];
                ok &= got.id == want.id && got.closed == want.closed
                    && got.opened == side_ * want.opened && got.bar == want.bar;
            }
        }
        if (!ok) {
            std::cerr << "FAIL " << row_.name << (side_ > 0 ? " buy" : " sell");
            if (!ready)
                std::cerr << " NOT COMPARED: completed " << done << "/1, status "
                          << last_run_status() << "/0, error '" << last_error() << "'/'', last bar "
                          << last_bar << "/7";
            if (!aligned)
                std::cerr << " NOT COMPARED: fill counts " << fills.size() << '/' << row_.fills.size();
            std::cerr << " expected (id closed opened bar)";
            for (const auto& f : row_.fills)
                std::cerr << " [" << f.id << ' ' << f.closed << ' ' << side_ * f.opened << ' ' << f.bar << ']';
            std::cerr << " position " << side_ * row_.position << "; got";
            for (const auto& f : fills)
                std::cerr << " [" << f.id << ' ' << f.closed << ' ' << f.opened << ' ' << f.bar << ']';
            std::cerr << " position " << live_position_size() << '\n';
        }
        return ok;
    }

private:
    void send(const char* id, int qty, Level level, int group) {
        bool buy = side_ > 0;
        double stop = missing, limit = missing;
        switch (level) {
        case Level::Market: break;
        case Level::Near: stop = price + 2 * side_; break;
        case Level::Middle: stop = price + 4 * side_; break;
        case Level::Far: stop = price + 8 * side_; break;
        case Level::OppositeStop: buy = !buy; stop = price - 2 * side_; break;
        case Level::OppositeLimit: buy = !buy; limit = price + 4 * side_; break;
        case Level::FarOppositeLimit: buy = !buy; limit = price + 8 * side_; break;
        }
        const bool entry = row_.call == Call::Entry
            || row_.call == (*id == 'A' ? Call::EntryThenOrder : Call::OrderThenEntry);
        if (entry) strategy_entry(id, buy, limit, stop, qty, "", "g", group);
        else strategy_order(id, buy, qty, limit, stop, "g", group);
    }

    const Row& row_;
    int side_;
};

bool group_arguments() {
    using pineforge::order_machine::Group;
    const auto maps_to = [](const char* name, int type, Group::Kind kind, const char* expected) {
        const auto group = pine::orders::oca_group(name, type);
        if (group.kind == kind && group.name == expected) return true;
        std::cerr << "FAIL group '" << name << "' type " << type << ": got "
                  << group.kind << " '" << group.name << "', expected "
                  << kind << " '" << expected << "'\n";
        return false;
    };
    bool ok = maps_to("g", cancel, Group::Cancel, "g");
    ok &= maps_to("g", reduce, Group::Reduce, "g");
    ok &= maps_to("", cancel, Group::None, "");
    ok &= maps_to("", reduce, Group::None, "");
    ok &= maps_to("g", 0, Group::None, "");
    ok &= maps_to("g", 3, Group::None, "");
    return ok;
}
} // namespace

int main() {
    bool ok = group_arguments();
    for (int side : {1, -1})
        for (const auto& row : rows) ok &= Book(row, side).check();
    return ok ? 0 : 1;
}
