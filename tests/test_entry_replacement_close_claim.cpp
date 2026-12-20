#include "entry_amount_fixture.hpp"

namespace {
using namespace entry_amount;

class Probe final : public Host {
public:
    using Host::Host;
    void on_source_bar(const Bar&) override {
        last_bar = pine_bar_index();
        if (last_bar != 0 && last_bar != 1) return;
        const double limit = last_bar == 0 ? 96 : 92;
        entry("limit", true, limit);
        auto& row = rows[last_bar];
        observed[last_bar] = pending_order_count() == 1
            && pending_intent_view().copy_v1(0, &row) == 0
            && std::string(row.id) == "limit" && row.is_long && row.limit_price == limit
            && live_position_size() == 0 && fills.empty();
    }
    pf_pending_order_v1_t rows[2]{};
    bool observed[2]{};
};

bool check(Amount a) {
    Probe p(a);
    // Cross the old price alone, then the new one. Derived from rules
    // 5 and 18, not measured: 825/184 buys 4.25; 850/184 buys 4.5.
    const bool done = p.completed({flat(0, 120), flat(1, 120), flat(2, 94), flat(3, 92)});
    if (!done || !p.observed[0] || !p.observed[1]) {
        std::fprintf(stderr, "NOT COMPARED %s: complete %d/1 limits %d/1 then %d/1\n",
                     name(a), done, p.observed[0], p.observed[1]);
        return false;
    }
    const auto* fill = p.only_fill("limit");
    const double size = a == Amount::Cash ? 4.25 : 4.5;
    const bool ok = p.rows[0].qty == 4.25 && p.rows[1].qty == size && fill
        && p.fills.size() == 1 && fill->bar == 3 && fill->price == 92
        && fill->closed == 0 && fill->opened == size && p.live_position_size() == size
        && !p.pending_order_count() && !p.closed_trade_count();
    return report(ok ? "PASS" : "FAIL", "replacement opens without a close", a);
}
} // namespace

int main() {
    bool ok = true;
    for (auto a : {Amount::Cash, Amount::Equity}) ok &= check(a);
    return ok ? 0 : 1;
}
