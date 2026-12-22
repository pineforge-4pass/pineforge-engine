#include "entry_amount_fixture.hpp"

#include <iostream>
#include <vector>

namespace {
using namespace entry_amount;
constexpr double U = 1000;

class Script final : public Host {
public:
    Script() : Host(Amount::Fixed) {}

    void on_source_bar(const Bar&) override {
        constexpr double hi = 2, lo = 1, far = 0.25;
        last_bar = pine_bar_index();
        if (last_bar == 0) {
            // src/source/order_link.cpp:20 ranks by mixed base-31 hash slot,
            // then younger name first. Of 16 slots (include/pineforge/order_machine.hpp:1373),
            // B's id "B2" takes 2096 & 15 = 0, "A" takes 65 & 15 = 1.
            // B is also oldest for the plain sell (src/order_machine.cpp:89).
            strategy_entry("B2", true, missing, missing, 2 * U);
            strategy_entry("A", true, missing, missing, 2 * U);
        }
        if (last_bar == 1) {
            strategy_exit("X", "A", hi, lo, missing, missing, missing,
                          missing, "", missing, "G");
            strategy_order("T", false, 2 * U, far);
        }
        if (last_bar == 2) strategy_entry("A", true, missing, missing, 3 * U);
        if (last_bar == 4 && signed_position_size() > 0)
            strategy_order("Z", false, signed_position_size());
    }
};

struct Sale {
    const char* entry;
    int opened;
    const char* exit;
    int closed;
    double units;
};

bool check(const char* side, Bar touch, const std::vector<Sale>& expected) {
    Script script;
    const bool done = script.completed({flat(0, 1.5), flat(1, 1.5), flat(2, 1.5),
                                        flat(3, 1.5), touch, flat(5, 1.5)});
    const auto count = script.closed_trade_count();
    // Derived, not measured (rules 9, 13 and 14): the script finishes flat.
    if (!done || script.last_run_status() != 0 || count != expected.size()) {
        std::cerr << "FAIL " << side << ": NOT COMPARED: completed " << done
                  << "/1, last bar " << script.last_bar << "/5, status "
                  << script.last_run_status() << "/0, error '" << script.last_error()
                  << "'/'', closed trades " << count << '/' << expected.size() << '\n';
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < count; ++i) {
        const auto t = script.closed_trade(i);
        const auto& s = expected[i];
        if (t.is_long && t.entry_id == s.entry && t.entry_bar_index == s.opened
            && t.exit_id == s.exit && t.exit_bar_index == s.closed && t.qty == s.units)
            continue;
        std::cerr << "FAIL " << side << " trade " << i << ": got "
                  << (t.is_long ? "long " : "short ") << t.entry_id << '@' << t.entry_bar_index
                  << " -> " << t.exit_id << '@' << t.exit_bar_index << " units " << t.qty
                  << ", expected long " << s.entry << '@' << s.opened << " -> " << s.exit
                  << '@' << s.closed << " units " << s.units << '\n';
        ok = false;
    }
    if (script.live_position_size() != 0) {
        std::cerr << "FAIL " << side << ": final units " << script.live_position_size() << "/0\n";
        ok = false;
    }
    return ok;
}
} // namespace

int main() {
    // Derived, not measured (rules 9, 13 and 14): X takes A1, then 3U - 2U on A2.
    bool ok = check("limit", bar(4, 1.5, 2.25, 1.5, 1.5),
                    {{"B2", 1, "T", 2, 2 * U}, {"A", 1, "X", 4, 2 * U},
                     {"A", 3, "X", 4, U}, {"A", 3, "Z", 5, 2 * U}});
    // Derived, not measured (rules 9, 13 and 14): both stops keep their collected units.
    ok &= check("gap stop", flat(4, 0.75),
                {{"B2", 1, "T", 2, 2 * U}, {"A", 1, "X", 4, 2 * U}, {"A", 3, "X", 4, 3 * U}});
    return ok ? 0 : 1;
}
