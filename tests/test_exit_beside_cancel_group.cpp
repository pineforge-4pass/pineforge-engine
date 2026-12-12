// An exit that names a group keeps working when another order of that name fills.
#include "entry_amount_fixture.hpp"

#include <iostream>
#include <vector>

namespace {
using namespace entry_amount;
constexpr double price = 48;
constexpr int cancel_group = 1, reduce_group = 2;

struct Leg {
    const char* id;
    int closed, opened, bar;
};

// The prices and signed units below are mirrored for a sell.
struct Row {
    const char* name;
    const char* sends;
    int group;       // the kind of O's group
    bool stop;       // X has a stop on the losing side, not a limit
    std::vector<Leg> fills;
    int position;
};

const std::vector<Leg> own{{"O", 0, 4, 2}, {"X", 4, 0, 4}};
const std::vector<Leg> other{{"O", 0, 4, 2}, {"E", 0, 7, 3}, {"X", 7, 0, 4}};
const Row rows[] = {
    // Recorded on TradingView 2026-12-12: the cancel member fills first, the working exit fills later in full.
    {"working exit", "held", cancel_group, false, {{"H", 0, 7, 1}, {"O", 0, 4, 2}, {"X", 7, 0, 4}}, 4},
    // Recorded on TradingView 2026-12-13: an exit that still waits for its entry loses nothing when a
    // member of its name fills, whatever the kind of the group. It joins the group at its entry's fill.
    {"exit of the member", "own", cancel_group, false, own, 0},
    {"exit of the member, stop", "own", cancel_group, true, own, 0},
    {"exit of the member, reduce", "own", reduce_group, false, own, 0},
    {"exit of another entry", "other", cancel_group, false, other, 4},
    {"exit of another entry, stop", "other", cancel_group, true, other, 4},
    {"exit of another entry, reduce", "other", reduce_group, false, other, 4},
};

class Book final : public Host {
public:
    Book(const Row& row, int side) : Host(Amount::Fixed), row_(row), side_(side) {}

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        const bool buy = side_ > 0;
        const std::string sends = row_.sends;
        if (last_bar == 0 && sends == "held") strategy_entry("H", buy, missing, missing, 7);
        if (last_bar != 1) return;
        strategy_entry("O", buy, missing, price + 2 * side_, 4, "", "g", row_.group);
        if (sends == "other") strategy_entry("E", buy, missing, price + 4 * side_, 7);
        const char* from = sends == "held" ? "H" : sends == "own" ? "O" : "E";
        const double limit = row_.stop ? missing : price + 8 * side_;
        const double stop = row_.stop ? price - 8 * side_ : missing;
        strategy_exit("X", from, limit, stop, missing, missing, missing, 100, "", missing, "g");
    }

    bool check() {
        const auto reach = [&](int index, int distance) {
            const double end = price + side_ * distance;
            return bar(index, price, end > price ? end : price, end < price ? end : price, price);
        };
        const bool done = completed({flat(0, price), flat(1, price), reach(2, 3), reach(3, 5),
                                     reach(4, row_.stop ? -9 : 9), flat(5, price)});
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
                std::cerr << " NOT COMPARED: completed " << done << "/1, status " << last_run_status()
                          << "/0, error '" << last_error() << "'/'', last bar " << last_bar << "/5";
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
    const Row& row_;
    int side_;
};
} // namespace

int main() {
    int passed = 0, failed = 0;
    for (int side : {1, -1})
        for (const auto& row : rows) ++(Book(row, side).check() ? passed : failed);
    std::cout << passed << " passed, " << failed << " failed, 0 skipped\n";
    return failed == 0 ? 0 : 1;
}
