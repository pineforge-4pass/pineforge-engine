#include <orders/call.hpp>
#include <pineforge/order_money.hpp>
#include <pineforge/order_run.hpp>

#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {
using namespace pineforge::order_machine;
constexpr double tick = 0.01;
constexpr auto buy = Side::Buy, sell = Side::Sell;
constexpr std::size_t cap = 20;
int failures = 0;

struct Path {
    int open, first, second, last;
};
constexpr Path F{50, 53, -30, -20}, R{-50, -53, 30, 20};
constexpr Path N{-50, -47, -70, -65}, P{-50, -53, -30, -35};

enum Kind { ExitStop, PlainStop, PlainLimit, EntryStop, EntryLimit, PlainStopLimit };
struct Row {
    const char* id;
    Side side;
    Kind kind;
    int level, fill;
    int limit = 0; // of a stop-limit, whose level is its stop
};
using Rows = std::vector<Row>;

struct Scenario final : Host {
    const Rows& rows;
    Market grid{1, tick};
    Account account{grid, {1'000'000, 1, 0, 0}};
    pine::orders::Desk desk{grid, &account};
    Run run{desk, {}, *this};
    int calculations = 0;
    std::map<std::string, std::vector<double>> fills;

    explicit Scenario(const Rows& orders) : rows(orders) {}

    bool passed(double) override { return false; }

    void calculate(double, bool closing) override {
        if (!closing || calculations++ != 0) return;
        for (const auto& row : rows) {
            const pine::orders::Call call{row.id, row.id};
            const double level = row.level * tick;
            if (row.kind == ExitStop || row.kind == EntryStop) {
                const auto lot = std::string("lot-") + row.id;
                desk.entry({lot, lot}, row.side == sell ? buy : sell, 1, cap);
                if (row.kind == ExitStop) {
                    desk.exit(call, {lot}, pineforge::QuantityIntent::all(), {{Price::Stop, level}});
                    continue;
                }
            }
            const bool limit = row.kind == PlainLimit || row.kind == EntryLimit;
            const Price price = row.kind == PlainStopLimit
                ? Price{Price::StopLimit, level, row.limit * tick}
                : Price{limit ? Price::Limit : Price::Stop, level};
            if (row.kind == EntryStop || row.kind == EntryLimit)
                desk.entry(call, row.side, 1, cap, price);
            else
                desk.order(call, row.side, 1, price);
        }
    }

    void filled(const Fill& fill) override {
        if (calculations == 1 && !fill.refused)
            fills[fill.terms.key].push_back(fill.price / tick);
    }

    void walk(Path path, bool last) {
        run.open(path.open * tick);
        run.move(path.first * tick);
        run.move(path.second * tick);
        if (last) run.close(path.last * tick);
        else run.move(path.last * tick);
    }
};

void check(const char* name, std::initializer_list<Path> pieces, const Rows& rows) {
    Scenario scenario(rows);
    const int open = pieces.begin()->open;
    scenario.walk({open, open - 3, open + 3, open}, true);
    for (auto it = pieces.begin(); it != pieces.end(); ++it)
        scenario.walk(*it, it + 1 == pieces.end());

    for (const auto& row : rows) {
        const auto& prices = scenario.fills[row.id];
        if (prices.size() == 1 && std::abs(prices.front() - row.fill) < 1e-9) continue;
        ++failures;
        std::cerr << "FAIL case " << name << ' ' << row.id << ": expected " << row.fill << " ticks, ";
        if (prices.size() != 1)
            std::cerr << "NOT COMPARED: expected 1 fill, got " << prices.size() << '\n';
        else
            std::cerr << "got " << prices.front() << " ticks\n";
    }
}

void chart_and_smaller_bars() {
    const Rows falling{
        {"S10", sell, ExitStop, 10, 10}, {"S1", sell, ExitStop, 1, 1},
        // In 1 and in piece b of 3, S0 hides the stops; Lm1 takes the walk to -1.
        {"S0", sell, ExitStop, 0, -1}, {"Sm1", sell, ExitStop, -1, -1},
        {"Sm10", sell, ExitStop, -10, -10},
        {"L1", buy, PlainLimit, 1, 1}, {"Lm1", buy, PlainLimit, -1, -1},
    };
    // measured, case 1
    check("1", {F}, falling);
    // measured, case 2
    check("2", {R}, {
        {"Bm10", buy, ExitStop, -10, -10}, {"Bm1", buy, ExitStop, -1, -1},
        // After -1, B0 hides the stops; K1 takes the walk to +1.
        {"B0", buy, ExitStop, 0, 1}, {"B1", buy, ExitStop, 1, 1},
        {"B10", buy, ExitStop, 10, 10},
        {"Km1", sell, PlainLimit, -1, -1}, {"K1", sell, PlainLimit, 1, 1},
    });
    // measured, case 3
    check("3", {{50, 53, 20, 22}, {22, 24, -8, -6}, {-6, -4, -30, -20}}, falling);
    // The second open jumps over six orders. Only B10 is still ahead.
    // measured, case 4
    check("4", {{-50, -53, -40, -42}, {5, 4, 30, 20}}, {
        {"Bm10", buy, ExitStop, -10, 5}, {"Bm1", buy, ExitStop, -1, 5},
        {"B0", buy, ExitStop, 0, 5}, {"B1", buy, ExitStop, 1, 5},
        {"B10", buy, ExitStop, 10, 10},
        {"Km1", sell, PlainLimit, -1, 5}, {"K1", sell, PlainLimit, 1, 5},
    });
}

void waiting_orders() {
    // At zero neither stop supplies a point. Both fill at the low or high.
    // measured, case 5
    check("5", {F}, {{"S0", sell, ExitStop, 0, -30}, {"O0", sell, PlainStop, 0, -30}});
    // measured, case 6
    check("6", {R}, {{"B0", buy, ExitStop, 0, 30}, {"O0", buy, PlainStop, 0, 30}});
    // S0 hides Sm3, so the low takes both stops.
    // measured, case 7
    check("7", {F}, {{"S0", sell, ExitStop, 0, -30}, {"Sm3", sell, ExitStop, -3, -30}});
    // Only the limit supplies a point. The stop fills there, at +7 or -7.
    // measured, case 8
    check("8", {R}, {{"B0", buy, ExitStop, 0, 7}, {"K7", sell, PlainLimit, 7, 7}});
    // measured, case 9
    check("9", {F}, {{"S0", sell, ExitStop, 0, -7}, {"Lm7", buy, PlainLimit, -7, -7}});
    // B0 hides B3, so the high takes both stops.
    // measured, case 10
    check("10", {R}, {{"B0", buy, ExitStop, 0, 30}, {"B3", buy, ExitStop, 3, 30}});
    // S0 hides the stops. Lm5 takes S0 and Sm3 to -5; Sm8 is next.
    // measured, case 11
    check("11", {F}, {
        {"S0", sell, ExitStop, 0, -5}, {"Sm3", sell, ExitStop, -3, -5},
        {"Lm5", buy, PlainLimit, -5, -5}, {"Sm8", sell, ExitStop, -8, -8},
    });
    // B0 and K0 hide both kinds. B0 fills at the high; the limits keep their levels.
    // measured, case 12
    check("12", {R}, {
        {"B0", buy, ExitStop, 0, 30}, {"K0", sell, PlainLimit, 0, 0},
        {"K5", sell, PlainLimit, 5, 5},
    });
    // measured, case 13
    check("13", {F}, {{"Sm3", sell, ExitStop, -3, -3}});
    // After Bm4, B0 hides B3 and B8. All three fill at the high.
    // measured, case 14
    check("14", {R}, {
        {"Bm4", buy, ExitStop, -4, -4}, {"B0", buy, ExitStop, 0, 30},
        {"B3", buy, ExitStop, 3, 30}, {"B8", buy, ExitStop, 8, 30},
    });
    // The entry stop supplies no point, so T fills at the low.
    // measured, case 15
    check("15", {F}, {{"T", sell, EntryStop, 0, -30}});
    // Neither zero supplies a point. S0 fills at the low and Z at its level.
    // measured, case 16
    check("16", {F}, {{"S0", sell, ExitStop, 0, -30}, {"Z", buy, EntryLimit, 0, 0}});
    // measured, case 17
    check("17", {N}, {{"S", sell, ExitStop, -60, -60}});
    // measured, case 18
    check("18", {P}, {{"B", buy, ExitStop, -40, -40}});
}

// The stop of a stop-limit is one of the stops. A second smaller bar leads the price back, so that each
// one that has been armed at the end of the way fills at its own limit.
void stop_limits() {
    // A hides B. Neither fills on the fall, and both do on the way back.
    // measured, case 19
    check("19", {F, {-20, -22, 5, 3}}, {
        {"A", sell, PlainStopLimit, 0, -2, -2}, {"B", sell, PlainStopLimit, -5, -7, -7},
    });
    // C hides D. Neither fills on the rise (measured); the way back is derived.
    // case 20
    check("20", {R, {20, 22, -5, -3}}, {
        {"C", buy, PlainStopLimit, 0, 2, 2}, {"D", buy, PlainStopLimit, 5, 7, 7},
    });
    // The stop-limit C hides the stop B3, which fills at the high.
    // Derived, not measured
    check("D3", {R, {20, 22, -5, -3}}, {
        {"C", buy, PlainStopLimit, 0, 2, 2}, {"B3", buy, ExitStop, 3, 30},
    });
    // The stop S0 hides the stop-limit B. S0 fills at the low.
    // Derived, not measured
    check("D4", {F, {-20, -22, 5, 3}}, {
        {"S0", sell, ExitStop, 0, -30}, {"B", sell, PlainStopLimit, -5, -7, -7},
    });
}

void derived_hidden_limits() {
    // S0 and L0 hide both kinds. S0 fills at the low; L0 and Lm5 keep their levels.
    // Derived, not measured
    check("D1", {F}, {
        {"S0", sell, ExitStop, 0, -30}, {"L0", buy, PlainLimit, 0, 0},
        {"Lm5", buy, PlainLimit, -5, -5},
    });
    // Step 1: From +53 toward -30 the nearest limit is L0 at 0 and the only stop is Sm8 at -8.
    // Step 2: L0 hides both limits for this step, including Lm5 at -5.
    // Step 3: Sm8 is the only visible level, so the walk goes to -8.
    // Step 4: Sm8 fills at -8. The two crossed limits fill at their levels, 0 and -5.
    // Derived, not measured
    check("D2", {F}, {
        {"L0", buy, PlainLimit, 0, 0}, {"Lm5", buy, PlainLimit, -5, -5},
        {"Sm8", sell, ExitStop, -8, -8},
    });
}
} // namespace

int main() {
    chart_and_smaller_bars();
    waiting_orders();
    stop_limits();
    derived_hidden_limits();
    return failures ? 1 : 0;
}
