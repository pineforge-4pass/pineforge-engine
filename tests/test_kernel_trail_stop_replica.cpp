// Compare the order machine's trailing stop with the kernel's level.
// A trail counts only whole ticks of offset. It drops the fraction, so less than one tick gives no distance.
// Check the working stop bit for bit on:
//
// - every best a sell trail and a buy trail move to on the bars of the tape
//   tests/fixtures/callback_lifecycle/carried-trail-14 (NYSE:F 15m, half-cent
//   prints such as 10.345 and 10.485), with whole-tick distances spelled as
//   the kernel resolves them (ticks x price tick) and the fractional
//   distances a re-priced bar carries (a print minus the best, and the
//   doubles beside it);
// - ladder bests in both decimal spellings (k x tick and k / n) on four price
//   ticks (0.01, 0.001, 1e-5 and 0.05), half-tick bests and off-grid bests;
// - no distance, which allows a fill on the first stop tick.
//
// A whole-tick distance that cannot move the stop past the best has no
// kernel level to compare. Count these refusals separately.

#include <orders/call.hpp>

#include "../src/native_matching.hpp"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace {

int tests_passed = 0;
int tests_failed = 0;

#define CHECK(expr)                                                            \
    do {                                                                       \
        if (!(expr)) {                                                         \
            std::printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #expr);     \
            ++tests_failed;                                                    \
        } else {                                                               \
            ++tests_passed;                                                    \
        }                                                                      \
    } while (0)

#ifndef PINEFORGE_CALLBACK_LIFECYCLE_FIXTURE_DIR
#error "PINEFORGE_CALLBACK_LIFECYCLE_FIXTURE_DIR must name tests/fixtures/callback_lifecycle"
#endif

struct Bar {
    double open = 0.0, high = 0.0, low = 0.0, close = 0.0;
};

std::vector<Bar> read_bars(const std::string& path) {
    std::vector<Bar> bars;
    std::ifstream in(path);
    std::string line;
    std::getline(in, line);  // header
    while (std::getline(in, line)) {
        std::stringstream row(line);
        std::string cell;
        std::vector<std::string> cells;
        while (std::getline(row, cell, ',')) cells.push_back(cell);
        if (cells.size() < 5) continue;
        bars.push_back({std::strtod(cells[1].c_str(), nullptr), std::strtod(cells[2].c_str(), nullptr),
                        std::strtod(cells[3].c_str(), nullptr), std::strtod(cells[4].c_str(), nullptr)});
    }
    return bars;
}

std::size_t compared = 0;
std::size_t refused = 0;

using pineforge::order_machine::Machine;

struct Best {
    double price, first_halt;
    using Visit = std::vector<pineforge::order_machine::Fill> (*)(Machine&, double);
    Visit visit;

    static Best open(double price) {
        return {price, price, [](Machine& m, double p) { return m.jump(p); }};
    }
};

std::optional<double> machine_trail_level(Best best, double distance, bool is_buy, double tick) {
    using namespace pineforge::order_machine;
    pine::orders::Desk machine({1, tick}, [](const std::string&, std::size_t, std::size_t) { return 0u; });
    machine.start();
    machine.order({"open", "open"}, is_buy ? Side::Sell : Side::Buy, 1);
    machine.jump(is_buy ? best.price + 2 * tick : best.price - 2 * tick);
    machine.start();
    machine.exit({"trail", "trail"}, {}, pineforge::QuantityIntent::all(),
                 {{Price::Trail, tick, true, distance}});

    // A gap open jumps over a start; the walk to an extreme or close visits its halt.
    const auto fills = best.visit(machine, best.price);
    if (fills.size() == 1 && fills.front().price_order.kind == Price::Stop)
        return fills.front().price_order.level;
    if (!fills.empty() || machine.lots().size() != 1) return std::nullopt;
    const auto& exits = machine.lots().front().exits;
    if (exits.size() != 1 || exits.front().work.size() != 1) return std::nullopt;
    const auto& stop = exits.front().work.front();
    if (stop.kind != Price::Stop) return std::nullopt;
    return stop.level;
}

// One level, the machine against the kernel, bit for bit.
void agree(Best sample, double distance, bool is_buy, double tick) {
    // A trail with no whole tick of distance fills at the first halt it visits.
    const double best = distance < tick ? sample.first_halt : sample.price;
    double kernel = 0.0;
    const bool representable = pineforge::native_matching::checked_trail_stop(
        best, distance, is_buy, &kernel, tick);
    if (!representable) {
        ++refused;
        return;
    }
    const auto level = machine_trail_level(sample, distance, is_buy, tick);
    const bool same = level && std::memcmp(&*level, &kernel, sizeof(double)) == 0;
    if (level) ++compared;
    if (!level) {
        std::printf("  NOT COMPARED: best=%.17g distance=%.17g %s tick=%.17g kernel=%.17g machine=no single stop\n",
                    best, distance, is_buy ? "buy" : "sell", tick, kernel);
    } else if (!same) {
        std::printf("  differs: best=%.17g distance=%.17g %s tick=%.17g kernel=%.17g machine=%.17g\n",
                    best, distance, is_buy ? "buy" : "sell", tick, kernel, *level);
    }
    CHECK(same);
}

// The distances a bar can carry for one best: whole ticks as acceptance
// resolves them (ticks x price tick), and the fractional distance from the
// best to a print, with the doubles on either side of it.
void distances_for(Best best, double print, bool is_buy, double tick) {
    for (const double ticks : {1.0, 5.0, 13.0, 14.0, 24.0, 1000.0})
        agree(best, ticks * tick, is_buy, tick);
    const double gap = is_buy ? print - best.price : best.price - print;
    if (gap > 0.0) {
        agree(best, gap, is_buy, tick);
        agree(best, std::nextafter(gap, 0.0), is_buy, tick);
        agree(best, std::nextafter(gap, std::numeric_limits<double>::infinity()), is_buy, tick);
    }
    agree(best, 0.0, is_buy, tick);
}

// Every best the walk moves to on the tape's bars: the open, then the two
// extremes, then the close, a buy trail's best falling with the lows and a
// sell trail's rising with the highs.
void walk_tape_bests() {
    const std::string path =
        std::string(PINEFORGE_CALLBACK_LIFECYCLE_FIXTURE_DIR) + "/carried-trail-14/bars.csv";
    const std::vector<Bar> bars = read_bars(path);
    CHECK(bars.size() == 78u);
    const double tick = 0.01;
    for (const bool is_buy : {true, false}) {
        const auto walk = [&](double price, Best::Visit visit) {
            const double direction = is_buy ? -1 : 1;
            const double opening = std::floor((price - direction * 2 * tick) / tick + 0.5);
            return Best{price, (opening + direction) * tick, visit};
        };
        const auto extreme = [](Machine& m, double p) { return m.extreme(p); };
        const auto close = [](Machine& m, double p) { return m.point(p); };
        Best best = walk(is_buy ? bars.front().high : bars.front().low, extreme);
        for (const Bar& bar : bars) {
            const bool high_first = std::abs(bar.open - bar.high) < std::abs(bar.open - bar.low);
            const Best points[] = {Best::open(bar.open),
                                   walk(high_first ? bar.high : bar.low, extreme),
                                   walk(high_first ? bar.low : bar.high, extreme),
                                   walk(bar.close, close)};
            for (const auto& print : points) {
                distances_for(best, print.price, is_buy, tick);
                const bool improves = is_buy ? print.price < best.price : print.price > best.price;
                if (improves) best = print;
            }
        }
    }
}

// Ladder bests in both spellings, half-tick and off-grid bests, on four ticks.
void grid_bests() {
    struct Grid {
        double tick;
        double n;  // 1 / tick
        double anchor;
    };
    const Grid grids[] = {{0.01, 100.0, 10.35}, {0.001, 1000.0, 3331.65},
                          {1e-5, 100000.0, 1.13785}, {0.05, 20.0, 24300.05}};
    for (const Grid& g : grids) {
        const double k0 = std::round(g.anchor / g.tick);
        for (int step = -40; step <= 40; ++step) {
            const double k = k0 + step;
            const double spellings[] = {k * g.tick, k / g.n, (k + 0.5) * g.tick, (k + 0.5) / g.n,
                                        (k + 0.25) * g.tick, (k + 0.75) / g.n};
            for (const double best : spellings) {
                for (const bool is_buy : {true, false}) {
                    const double print = is_buy ? best + 14.5 * g.tick : best - 14.5 * g.tick;
                    distances_for(Best::open(best), print, is_buy, g.tick);
                }
            }
        }
    }
}

}  // namespace

int main() {
    std::printf("=== order machine and kernel trailing-stop levels ===\n");
    walk_tape_bests();
    grid_bests();
    std::printf("levels compared %zu, refused by the kernel %zu\n",
                compared, refused);
    CHECK(compared > 10000u);
    std::printf("\n%d passed, %d failed\n", tests_passed, tests_failed);
    return tests_failed ? 1 : 0;
}
