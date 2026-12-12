#include "entry_amount_fixture.hpp"

#include <iostream>

namespace {
using namespace entry_amount;
constexpr double price = 80;

struct Leg {
    const char* id;
    double closed, opened;
};

class Book;
struct Row {
    const char* name;
    int held, gap;
    bool at_close;
    void (*send)(Book&);
    std::vector<Leg> fills;
    int position;
};

class Book final : public Host {
public:
    Book(const Row& row, int side)
        : Host(Amount::Fixed, row.at_close), row_(row), side_(side) {}

    // Offsets are for buys. Mirror every level and the gap for sells.
    void stop(const char* id, int offset) {
        strategy_order(id, side_ > 0, 1, missing, price + side_ * offset);
    }
    void limit(const char* id, int offset) {
        strategy_order(id, side_ > 0, 1, price + side_ * offset, missing);
    }
    void turn() { strategy_entry("turn", side_ > 0, missing, price - side_, 1); }
    void cut() {
        strategy_exit("cut", "held", missing, price - 2 * side_, missing, missing, missing, 100, "", 1);
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == 0 && row_.held)
            strategy_entry("held", side_ < 0, missing, missing, row_.held);
        if (last_bar == 1) {
            before_ = live_position_size();
            fills.clear();
            row_.send(*this);
        }
    }

    bool check() {
        const double open = price + side_ * row_.gap;
        const bool done = completed({flat(0, price), flat(1, price), flat(2, open)});
        const auto name = std::string(row_.name) + (side_ > 0 ? " buy" : " sell");
        if (!done || last_run_status() != 0 || before_ != -side_ * row_.held) {
            std::cerr << "NOT COMPARED " << name << ": completed " << done << "/1, status "
                      << last_run_status() << "/0, error '" << last_error() << "'/'', last bar "
                      << last_bar << "/2, held " << before_ << '/' << -side_ * row_.held << '\n';
            return false;
        }
        if (fills.size() != row_.fills.size()) {
            std::cerr << "FAIL " << name << ": sequence NOT COMPARED, fill count "
                      << fills.size() << '/' << row_.fills.size() << '\n';
            return false;
        }
        const int bar_index = row_.at_close ? 1 : 2;
        const auto phase = row_.at_close ? NativePathPhase::Close : NativePathPhase::Open;
        bool ok = live_position_size() == side_ * row_.position;
        for (std::size_t i = 0; i < fills.size(); ++i) {
            const auto& got = fills[i];
            const auto& want = row_.fills[i];
            ok &= got.id == want.id && (i == 0 || fills[i - 1].ordinal < got.ordinal);
            ok &= got.closed == want.closed && got.opened == side_ * want.opened;
            ok &= got.bar == bar_index && got.phase == phase && got.price == open;
        }
        if (!ok) {
            std::cerr << "FAIL " << name << ": expected bar " << bar_index << " phase " << int(phase)
                      << " price " << open << " (id, closed, opened)";
            for (const auto& leg : row_.fills)
                std::cerr << " [" << leg.id << ' ' << leg.closed << ' ' << side_ * leg.opened << ']';
            std::cerr << " position " << side_ * row_.position << "; got";
            for (const auto& f : fills)
                std::cerr << " [" << f.id << ' ' << f.closed << ' ' << f.opened << " bar "
                          << f.bar << " phase " << int(f.phase) << " price " << f.price << ']';
            std::cerr << " position " << live_position_size() << '\n';
        }
        return ok;
    }

private:
    const Row& row_;
    int side_;
    double before_ = missing;
};

void stops(Book& b) { b.stop("A", -3); b.stop("B", -1); }
void reverse_stops(Book& b) { b.stop("B", -1); b.stop("A", -3); }
void limits(Book& b) { b.limit("A", 3); b.limit("B", 1); }
void reverse_limits(Book& b) { b.limit("B", 1); b.limit("A", 3); }

const Row rows[] = {
    {"stops", 0, 0, false, stops, {{"B", 0, 1}, {"A", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): the hardest level fills first.
    {"reverse stops", 0, 0, false, reverse_stops, {{"B", 0, 1}, {"A", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): the hardest level fills first.
    {"limits", 0, 0, false, limits, {{"B", 0, 1}, {"A", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): the hardest level fills first.
    {"reverse limits", 0, 0, false, reverse_limits, {{"B", 0, 1}, {"A", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): the hardest level fills first.
    {"gap", 0, 4, false, [](Book& b) { b.stop("A", 1); b.stop("B", 3); },
        {{"B", 0, 1}, {"A", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): the hardest level fills first.
    {"reverse gap", 0, 4, false, [](Book& b) { b.stop("B", 3); b.stop("A", 1); },
        {{"B", 0, 1}, {"A", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): the hardest level fills first.
    {"closing stops", 0, 0, true, stops, {{"B", 0, 1}, {"A", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): the hardest level fills first.
    {"reverse closing stops", 0, 0, true, reverse_stops, {{"B", 0, 1}, {"A", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): the hardest level fills first.
    {"closing limits", 0, 0, true, limits, {{"B", 0, 1}, {"A", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): the hardest level fills first.
    {"reverse closing limits", 0, 0, true, reverse_limits, {{"B", 0, 1}, {"A", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): the hardest level fills first.
    {"equal stops", 0, 0, false, [](Book& b) { b.stop("A", -1); b.stop("B", -1); },
        {{"A", 0, 1}, {"B", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): one level fills in call order.
    {"reverse equal stops", 0, 0, false, [](Book& b) { b.stop("B", -1); b.stop("A", -1); },
        {{"B", 0, 1}, {"A", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): one level fills in call order.
    {"equal limits", 0, 0, false, [](Book& b) { b.limit("A", 1); b.limit("B", 1); },
        {{"A", 0, 1}, {"B", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): one level fills in call order.
    {"reverse equal limits", 0, 0, false, [](Book& b) { b.limit("B", 1); b.limit("A", 1); },
        {{"B", 0, 1}, {"A", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): one level fills in call order.
    {"middle exit", 3, 0, false, [](Book& b) { b.cut(); stops(b); },
        {{"B", 1, 0}, {"cut", 1, 0}, {"A", 1, 0}}, 0},  // Measured on TradingView (2026-12-12): the hardest level fills first.
    {"entry first", 1, 0, false, [](Book& b) { b.turn(); b.stop("A", -3); },
        {{"turn", 1, 1}, {"A", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): the hardest level fills first.
    {"order first", 1, 0, false, [](Book& b) { b.stop("A", -3); b.turn(); },
        {{"turn", 1, 1}, {"A", 0, 1}}, 2},  // Measured on TradingView (2026-12-12): the hardest level fills first.
};
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows)
        for (int side : {1, -1}) ok &= Book(row, side).check();
    return ok ? 0 : 1;
}
