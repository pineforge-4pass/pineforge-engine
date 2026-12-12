#include "entry_amount_fixture.hpp"

namespace {
using namespace entry_amount;

struct Row {
    const char* name;
    double held, limit, stop, next_open;
    bool placed, filled;
};

// Derived: equity 20000, full margin, no fees, point value 2, tick 0.25.
// After 75 lots at 80 the remaining 8000 buys 40 at exactly 100.
// A resting sell limit, like a buy stop, raises the quote above the mark.
constexpr Row rows[]{
    {"long over", 75, missing, 100.25, 100.25, false, false},
    {"long exact", 75, missing, 100, 100, true, true},
    {"short over", -75, 100.25, missing, 100.25, false, false},
    {"flat", 0, missing, 100.25, 100.25, true, true},
    // Derived, not measured: the held lots still use their calling mark at the open.
    // expectation corrected: 1 -> 0 fills, because 40 * 110 * 2 exceeds the remaining 8000.
    {"gap after admission", 75, missing, 100, 110, true, false},
};

class Book final : public Host {
public:
    explicit Book(const Row& row) : Host(Amount::Fixed, false, 2, 100), row_(row) {
        set_syminfo_string("tickerid", "AAA:XXX");
    }

    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        const bool buy = row_.held >= 0;
        if (last_bar == 0 && row_.held != 0)
            strategy_entry("held", buy, missing, missing, std::abs(row_.held));
        if (last_bar != 1) return;
        held = live_position_size();
        before = pending_order_count();
        strategy_entry("add", buy, row_.limit, row_.stop, 40);
        after = pending_order_count();
    }

    double held = missing;
    int before = -1, after = -1;

private:
    const Row& row_;
};

bool check(const Row& row) {
    Book book(row);
    const bool done = book.completed({flat(0, 80), flat(1, 80), flat(2, row.next_open)});
    const auto* seed = book.only_fill("held");
    const bool seeded = row.held == 0 ? !seed
        : seed && seed->bar == 1 && seed->price == 80 && seed->opened == row.held && seed->closed == 0;
    if (!done || !seeded || book.held != row.held || book.before != 0 || book.after < 0) {
        std::fprintf(stderr, "%s NOT COMPARED: completed %d/1 error '%s'/'' seed %d/1 "
                     "held %g/%g before %d/0 after %d/observed\n", row.name, int(done),
                     book.last_error().c_str(), int(seeded), book.held, row.held, book.before, book.after);
        return false;
    }
    // Observe refusal at the call, before a fill check could hide it.
    const int expected = int(row.filled);
    const int count = int(row.held != 0) + expected;
    if (book.after != int(row.placed) || book.fills.size() != static_cast<std::size_t>(count)) {
        std::fprintf(stderr, "%s FAIL: pending at call %d/%d fills %zu/%d; "
                     "fill details NOT COMPARED\n", row.name, book.after, int(row.placed), book.fills.size(), count);
        return false;
    }
    const auto* add = book.only_fill("add");
    const double opened = row.held < 0 ? -40 : 40;
    const double position = row.held + expected * opened;
    if (book.live_position_size() == position && (row.filled
            ? add && add->bar == 2 && add->price == row.next_open && add->opened == opened && add->closed == 0
            : !add)) return true;
    std::fprintf(stderr, "%s FAIL: add %d/%d bar %d/2 price %g/%g opened %g/%g closed %g/0 "
                 "position %g/%g\n", row.name, int(add != nullptr), expected, add ? add->bar : -1,
                 add ? add->price : missing, row.next_open, add ? add->opened : 0, expected * opened,
                 add ? add->closed : 0, book.live_position_size(), position);
    return false;
}
} // namespace

int main() {
    bool ok = true;
    for (const auto& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}
