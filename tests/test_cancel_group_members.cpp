#include "entry_amount_fixture.hpp"

#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace entry_amount;
constexpr double price = 48;
constexpr int cancel_group = 1, reduce_group = 2;

enum class Call { Entry, Order };
enum class Trigger { Market, Stop, FarStop, OppositeStop, OppositeLimit };

struct Leg {
    const char* id;
    int closed, opened, bar;
};

// The signs below are for a buy. Mirror both the prices and the book for a sell.
struct Row {
    const char* name;
    std::vector<Leg> fills;
    int position;
};

struct CloseRow {
    Row expected;
    const char* calls;
};

const CloseRow closing[] = {
    // Measured on TradingView (2026-12-12): the order closes, the entry opens and the close trades nothing.
    {{"order entry close", {{"held", 0, -2, 0}, {"X", 2, 0, 1}, {"Y", 0, 2, 1}}, 2}, "XYC"},
    // Measured on TradingView (2026-12-12): the order closes and the entry opens without a close call too.
    {{"order entry", {{"held", 0, -2, 0}, {"X", 2, 0, 1}, {"Y", 0, 2, 1}}, 2}, "XY"},
    // Measured on TradingView (2026-12-12): the entry turns, the order adds and the close trades nothing.
    {{"entry order close", {{"held", 0, -2, 0}, {"Y", 2, 2, 1}, {"X", 0, 2, 1}}, 4}, "YXC"},
    // Measured on TradingView (2026-12-12): the close trades first and the order takes the only entry slot.
    {{"close order entry", {{"held", 0, -2, 0}, {"__close__held", 2, 0, 1}, {"X", 0, 2, 1}}, 2}, "CXY"},
    // Measured on TradingView (2026-12-12): the first order closes, the next opens and the close trades nothing.
    {{"order order close", {{"held", 0, -2, 0}, {"X", 2, 0, 1}, {"Z", 0, 2, 1}}, 2}, "XZC"},
};

struct Pair {
    const char* name;
    Call first, second;
};

const Pair pairs[] = {
    {"entry entry", Call::Entry, Call::Entry},
    {"order order", Call::Order, Call::Order},
    {"entry order", Call::Entry, Call::Order},
    {"order entry", Call::Order, Call::Entry},
};

struct PairRow {
    Row expected;
    int group;
    Trigger first, second;
};

class Book final : public Host {
public:
    Book(const CloseRow& row, int side)
        : Host(Amount::Fixed, true, 1), side_(side), closing_(&row) {}
    Book(const Pair& pair, const PairRow& row, int side)
        : Host(Amount::Fixed, false, 3), side_(side), pair_(&pair), row_(&row) {}

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0 && closing_)
            strategy_entry("held", side_ < 0, missing, missing, 2);
        if (last_bar != 1) return;
        before_ = live_position_size();
        if (closing_) {
            for (const char* call = closing_->calls; *call; ++call) {
                switch (*call) {
                case 'C': strategy_close("held"); break;
                case 'Y': strategy_entry("Y", side_ > 0, missing, missing, 2, "", "g", cancel_group); break;
                case 'X': strategy_order("X", side_ > 0, 2, missing, missing, "g", cancel_group); break;
                case 'Z': strategy_order("Z", side_ > 0, 2, missing, missing, "g", cancel_group); break;
                }
            }
        } else {
            send(pair_->first, "A", 2, row_->first);
            send(pair_->second, "B", 6, row_->second);
        }
    }

    bool check() {
        // Reach the near stop before the far one, then cross the other
        // side. Visit both sides again to catch a member left working.
        const auto sweep = [&](int index) {
            return bar(index, price, price + (side_ > 0 ? 5 : 7),
                       price - (side_ > 0 ? 7 : 5), price);
        };
        const bool done = completed({flat(0, price), flat(1, price), sweep(2), sweep(3)});
        const Row& want = closing_ ? closing_->expected : row_->expected;
        const int held = closing_ ? -2 * side_ : 0;
        const bool ready = done && last_run_status() == 0 && before_ == held;
        const bool aligned = fills.size() == want.fills.size();
        bool ok = ready && aligned && live_position_size() == side_ * want.position;
        if (aligned) {
            for (std::size_t i = 0; i < fills.size(); ++i) {
                const auto& got = fills[i];
                const auto& leg = want.fills[i];
                ok &= got.id == leg.id && got.closed == leg.closed
                    && got.opened == side_ * leg.opened && got.bar == leg.bar;
            }
        }
        if (!ok) {
            std::cerr << "FAIL " << want.name << ' ' << (pair_ ? pair_->name : "")
                      << (side_ > 0 ? " buy" : " sell");
            if (!ready)
                std::cerr << " NOT COMPARED: completed " << done << "/1, status "
                          << last_run_status() << "/0, error '" << last_error() << "'/'', last bar "
                          << last_bar << "/3, held " << before_ << '/' << held;
            if (!aligned)
                std::cerr << " NOT COMPARED: fill counts " << fills.size() << '/' << want.fills.size();
            std::cerr << " expected (id closed opened bar)";
            for (const auto& leg : want.fills)
                std::cerr << " [" << leg.id << ' ' << leg.closed << ' ' << side_ * leg.opened << ' ' << leg.bar << ']';
            std::cerr << " position " << side_ * want.position << "; got";
            for (const auto& f : fills)
                std::cerr << " [" << f.id << ' ' << f.closed << ' ' << f.opened << ' ' << f.bar << ']';
            std::cerr << " position " << live_position_size() << '\n';
        }
        return ok;
    }

private:
    void send(Call call, const char* id, int qty, Trigger trigger) {
        const bool opposite = trigger == Trigger::OppositeStop || trigger == Trigger::OppositeLimit;
        const bool buy = (side_ > 0) != opposite;
        double limit = missing, stop = missing;
        switch (trigger) {
        case Trigger::Market: break;
        case Trigger::Stop: stop = price + 2 * side_; break;
        case Trigger::FarStop: stop = price + 4 * side_; break;
        case Trigger::OppositeStop: stop = price - 2 * side_; break;
        case Trigger::OppositeLimit: limit = price + 2 * side_; break;
        }
        if (call == Call::Entry) strategy_entry(id, buy, limit, stop, qty, "", "g", row_->group);
        else strategy_order(id, buy, qty, limit, stop, "g", row_->group);
    }

    int side_;
    const CloseRow* closing_ = nullptr;
    const Pair* pair_ = nullptr;
    const PairRow* row_ = nullptr;
    double before_ = missing;
};

bool check_pair(const Pair& pair, int side) {
    const int opened = pair.second == Call::Entry ? 6 : 4;
    const PairRow rows[] = {
        // Measured on TradingView (2026-12-12): only the first stop fills at a shared level.
        {{"cancel equal stops", {{"A", 0, 2, 2}}, 2}, cancel_group, Trigger::Stop, Trigger::Stop},
        // Measured on TradingView (2026-12-12): the near stop cancels the farther stop.
        {{"cancel far stop", {{"A", 0, 2, 2}}, 2}, cancel_group, Trigger::Stop, Trigger::FarStop},
        // Measured on TradingView (2026-12-12): the stop cancels the opposite limit at its price.
        {{"cancel limit", {{"A", 0, 2, 2}}, 2}, cancel_group, Trigger::Stop, Trigger::OppositeLimit},
        // Measured on TradingView (2026-12-12): the first stop reached cancels the stop on the other side.
        {{"cancel opposite stop", {{"A", 0, 2, 2}}, 2}, cancel_group, Trigger::Stop, Trigger::OppositeStop},
        // Measured on TradingView (2026-12-12): a market fill leaves the farther stop whole.
        {{"cancel market stop", {{"A", 0, 2, 2}, {"B", 0, 6, 2}}, 8}, cancel_group, Trigger::Market, Trigger::FarStop},
        // Measured on TradingView (2026-12-12): only an opposite entry adds the market fill to its transaction.
        {{"cancel market turn", {{"A", 0, 2, 2}, {"B", 2, -opened, 2}}, -opened}, cancel_group, Trigger::Market, Trigger::OppositeStop},
    };
    bool ok = true;
    for (const auto& row : rows) ok &= Book(pair, row, side).check();
    return ok;
}

const PairRow reductions[] = {
    // Measured on TradingView (2026-12-12): a market fill does not reduce the stop.
    {{"reduce market stop", {{"A", 0, 2, 2}, {"B", 0, 6, 2}}, 8}, reduce_group, Trigger::Market, Trigger::FarStop},
    // Measured on TradingView (2026-12-12): the near stop's fill comes off the farther stop.
    {{"reduce far stop", {{"A", 0, 2, 2}, {"B", 0, 4, 2}}, 6}, reduce_group, Trigger::Stop, Trigger::FarStop},
};
} // namespace

int main() {
    bool ok = true;
    for (int side : {1, -1}) {
        for (const auto& row : closing) ok &= Book(row, side).check();
        for (const auto& pair : pairs) {
            ok &= check_pair(pair, side);
            if (pair.first == pair.second)
                for (const auto& row : reductions) ok &= Book(pair, row, side).check();
        }
    }
    return ok ? 0 : 1;
}
