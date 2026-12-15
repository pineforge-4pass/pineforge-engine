#include "entry_amount_fixture.hpp"

namespace {
using namespace entry_amount;

struct Row {
    const char* name;
    bool buy, pending;
    double add;
    bool fits;
    double margin = 100;
    double liquidated = 0;
};

constexpr Row rows[]{
    // (a) Equity 20000, margin 100%, close/open 100, point value 2: 70 costs 14000, 40 + 70 costs 22000.
    {"held long", true, false, 70, false},
    // (b) Equity 20000, margin 100%, close/open 100, point value 2: 40 + 60 costs exactly 20000.
    {"funded long", true, false, 60, true},
    // Both entries fill in full. With zero margin they also stay open.
    {"pending long", true, true, 70, true, 0},
    // At 100% each fits separately. Together they need 22000. Rule 21b
    // sells 4 * (2000 / 200) after both buys, not at submission.
    // Margin sale and remaining long re-pinned without a reading.
    {"pending long with margin", true, true, 70, true, 100, 40},
    // (d) Equity 20000, margin 100%, close/open 100, point value 2: short 70 costs 14000, 40 + 70 costs 22000.
    {"held short", false, false, 70, false},
};

class Probe final : public Host {
public:
    Probe(const Row& row, double limit)
        : Host(Amount::Fixed, false, 3, row.margin), row(row), limit(limit) {}

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar == (row.pending ? 1 : 0))
            strategy_entry("seed", row.buy, missing, missing, 40);
        if (last_bar != 1) return;
        held = live_position_size();
        before = pending_order_count();
        strategy_entry("add", row.buy, limit, missing, row.add);
        // A refusal later at the fill would leave the add visible here.
        after = pending_order_count();
    }

    const Row& row;
    double limit, held = missing;
    int before = -1, after = -1;
};

bool check(const Row& row, bool priced) {
    // A marketable limit crosses the same next open as the market order.
    Probe p(row, priced ? (row.buy ? 101 : 99) : missing);
    const char* kind = priced ? "limit" : "market";
    const bool done = p.completed({flat(0, 100), flat(1, 100), flat(2, 100), flat(3, 100)});
    const int sign = row.buy ? 1 : -1;
    const double held = row.pending ? 0 : sign * 40;
    if (!done || p.held != held || p.before != int(row.pending)) {
        std::printf("NOT COMPARED %s %s: completed=%d/1 error='%s'/'' held=%g/%g pending=%d/%d\n",
                    row.name, kind, int(done), p.last_error().c_str(), p.held, held,
                    p.before, int(row.pending));
        return false;
    }
    const auto* seed = p.only_fill("seed");
    const auto* add = p.only_fill("add");
    const int expected = p.before + int(row.fits);
    const auto* cut = p.only_fill("__margin_call__");
    const auto count = (row.fits ? 2u : 1u) + (row.liquidated != 0);
    const double position = sign * (40 + (row.fits ? row.add : 0) - row.liquidated);
    const bool ok = p.after == expected && p.fills.size() == count
        && seed && seed->bar == (row.pending ? 2 : 1) && seed->price == 100
        && seed->opened == sign * 40 && seed->closed == 0
        && (row.fits ? add && add->bar == 2 && add->price == 100
                         && add->opened == sign * row.add && add->closed == 0
                     : !add)
        && (row.liquidated == 0 || (cut && cut == &p.fills.back() && cut->bar == 2
                                    && cut->price == 100 && cut->opened == 0
                                    && cut->closed == row.liquidated))
        && p.live_position_size() == position;
    std::printf("%s %s %s: pending at submit=%d/%d fills=%zu/%d position=%g/%g\n",
                ok ? "PASS" : "FAIL", row.name, kind, p.after, expected, p.fills.size(),
                int(count), p.live_position_size(), position);
    return ok;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) {
        ok &= check(row, false);
        if (!row.pending) ok &= check(row, true);
    }
    return ok ? 0 : 1;
}
