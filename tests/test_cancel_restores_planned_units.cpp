// A cancel that withdraws an order puts the units of every close of the same
// calculation back into what the script plans with, whichever order it
// withdraws. The closes themselves stay and fill. So the next entry meets the
// lots held before the close, and a second close is sent in full: it finds
// nothing left to close and opens the other side. A cancel that finds no
// order changes nothing, and cancel_all withdraws the closes as well.
// Every row is recorded on TradingView, on both sides.

#include "entry_amount_fixture.hpp"

#include <cstddef>
#include <iostream>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace entry_amount;

enum class Kind { Entry, Close, CloseAll, Cancel, CancelAll };

struct Call {
    Kind kind;
    const char* id = "";
    double units = 0;  // positive on the held side
};

struct Row {
    const char* name;
    int cap;
    std::vector<std::pair<const char*, double>> lots;
    bool exit;  // the first lot has a working exit X, far away
    std::vector<Call> calls;
    std::map<std::string, std::pair<double, double>> fills;  // closed, opened
};

class Book final : public Host {
public:
    Book(const Row& row, double side)
        : Host(Amount::Fixed, false, row.cap, 25), row_(row), side_(side) {
        auto config = fixture_configuration();
        config.calc_on_order_fills = false;
        config.commission_value = config.slippage = 0;
        configure_pine_strategy(config);
        set_syminfo_pointvalue(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        const auto next = static_cast<std::size_t>(last_bar);
        if (next < row_.lots.size())
            send({Kind::Entry, row_.lots[next].first, row_.lots[next].second});
        if (last_bar == 3 && row_.exit)
            strategy_exit("X", row_.lots.front().first, missing, side_ > 0 ? 50 : 150);
        if (last_bar != 4) return;
        position = live_position_size();
        for (const auto& call : row_.calls) send(call);
    }

    double position = 0;

private:
    void send(const Call& call) {
        ++line_;
        switch (call.kind) {
        case Kind::Entry:
            return strategy_entry(call.id, side_ * call.units > 0, missing, missing,
                                  std::abs(call.units));
        case Kind::Close: return strategy_close(call.id, "", missing, missing, false, line_);
        case Kind::CloseAll: return strategy_close_all();
        case Kind::Cancel: return strategy_cancel(call.id);
        case Kind::CancelAll: return strategy_cancel_all();
        }
    }
    const Row& row_;
    const double side_;
    std::uint64_t line_ = 0;
};

constexpr auto entry = Kind::Entry, close = Kind::Close, close_all = Kind::CloseAll,
               cancel = Kind::Cancel, cancel_all = Kind::CancelAll;

const Row rows[] = {
    {"close, entry, its cancel, entry", 2, {{"A", 2}, {"B", 3}}, false,
     {{close, "A"}, {entry, "P1", 1}, {cancel, "P1"}, {entry, "P2", 1}},
     {{"__close__A", {2, 0}}}},
    {"close, two entries", 2, {{"A", 2}, {"B", 3}}, false,
     {{close, "A"}, {entry, "P1", 1}, {entry, "P2", 1}},
     {{"__close__A", {2, 0}}, {"P1", {0, 1}}}},
    {"close, a cancel before its entry, two entries", 2, {{"A", 2}, {"B", 3}}, false,
     {{close, "A"}, {cancel, "P1"}, {entry, "P1", 1}, {entry, "P2", 1}},
     {{"__close__A", {2, 0}}, {"P1", {0, 1}}}},
    {"close_all, entry, its cancel, entry", 2, {{"A", 2}, {"B", 3}}, false,
     {{close_all}, {entry, "P1", 1}, {cancel, "P1"}, {entry, "P2", 1}},
     {{"__close__", {5, 0}}}},
    {"two closes, entry, its cancel, two entries", 2, {{"A", 2}, {"B", 3}}, false,
     {{close, "A"}, {close, "B"}, {entry, "P1", 1}, {cancel, "P1"}, {entry, "P2", 1},
      {entry, "P3", 1}},
     {{"__close__A", {2, 0}}, {"__close__B", {3, 0}}}},
    {"two closes, three entries", 2, {{"A", 2}, {"B", 3}}, false,
     {{close, "A"}, {close, "B"}, {entry, "P1", 1}, {entry, "P2", 1}, {entry, "P3", 1}},
     {{"__close__A", {2, 0}}, {"__close__B", {3, 0}}, {"P1", {0, 1}}, {"P2", {0, 1}}}},
    {"close, the cancel of a working exit, entry", 2, {{"A", 2}, {"B", 3}}, true,
     {{close, "A"}, {cancel, "X"}, {entry, "P2", 1}},
     {{"__close__A", {2, 0}}}},
    {"close, entry, cancel_all, entry", 2, {{"A", 2}, {"B", 3}}, false,
     {{close, "A"}, {entry, "P1", 1}, {cancel_all}, {entry, "P2", 1}}, {}},
    {"close, entry", 1, {{"L", 8}}, true,
     {{close, "L"}, {entry, "S", 3}}, {{"__close__L", {8, 0}}, {"S", {0, 3}}}},
    {"close, the cancel of the exit, entry", 1, {{"L", 8}}, true,
     {{close, "L"}, {cancel, "X"}, {entry, "S", 3}}, {{"__close__L", {8, 0}}}},
    {"close_all, the cancel of the exit, entry", 1, {{"L", 8}}, true,
     {{close_all}, {cancel, "X"}, {entry, "S", 3}}, {{"__close__", {8, 0}}}},
    {"close, the cancel of no order, entry", 1, {{"L", 8}}, true,
     {{close, "L"}, {cancel, "N"}, {entry, "S", 3}},
     {{"__close__L", {8, 0}}, {"S", {0, 3}}}},
    {"close twice, a turn", 1, {{"L", 8}}, true,
     {{close, "L"}, {close, "L"}, {entry, "T", -3}},
     {{"__close__L", {8, 0}}, {"T", {0, -3}}}},
    {"close, the cancel of the exit, close", 1, {{"L", 8}}, true,
     {{close, "L"}, {cancel, "X"}, {close, "L"}}, {{"__close__L", {8, -8}}}},
    {"close, the cancel of the exit, close, a turn", 1, {{"L", 8}}, true,
     {{close, "L"}, {cancel, "X"}, {close, "L"}, {entry, "T", -3}},
     {{"__close__L", {8, -8}}, {"T", {0, -3}}}},
};

std::string text(const std::map<std::string, std::pair<double, double>>& fills) {
    std::string out;
    for (const auto& fill : fills)
        out += fill.first + " closed " + std::to_string(fill.second.first)
            + " opened " + std::to_string(fill.second.second + 0.0) + "; ";
    return out;
}

bool check(const Row& row, double side) {
    Book book(row, side);
    const bool done = book.completed({flat(0, 100), flat(1, 100), flat(2, 100), flat(3, 100),
                                      flat(4, 100), flat(5, 100)});
    double held = 0;
    for (const auto& lot : row.lots) held += side * lot.second;
    std::map<std::string, std::pair<double, double>> got;
    for (const auto& fill : book.fills) {
        if (fill.bar != 5) continue;
        got[fill.id].first += fill.closed;
        got[fill.id].second += side * fill.opened;
    }
    const bool compared = done && book.position == held;
    if (compared && text(got) == text(row.fills)) return true;
    std::cerr << (compared ? "FAIL " : "NOT COMPARED ") << row.name
              << (side > 0 ? ", long" : ", short") << ": held " << book.position << '/' << held
              << ", fills " << text(got) << "expected " << text(row.fills)
              << "error '" << book.last_error() << "'\n";
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (double side : {1.0, -1.0}) ok &= check(row, side);
    return ok ? 0 : 1;
}
