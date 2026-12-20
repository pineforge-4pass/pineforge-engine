#pragma once

#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>

namespace waiting_exit {
using namespace pineforge;
namespace no = native_order;
constexpr double absent = std::numeric_limits<double>::quiet_NaN();

inline void need(bool condition, const char* reason) {
    if (!condition) throw std::runtime_error(reason);
}

template<std::size_t N>
std::array<Bar, N> bars() {
    std::array<Bar, N> tape{};
    for (std::size_t i = 0; i < N; ++i)
        tape[i] = {100, 101, 99, 100, 1000, 1704067200000LL + static_cast<std::int64_t>(i) * 60000};
    return tape;
}

class Host : public source::PineStrategyHost {
public:
    Host(bool any, int pyramiding = 1, bool on_close = false) {
        source::PineStrategyConfig config;
        config.close_entries_rule_any = any;
        config.pyramiding = pyramiding;
        config.process_orders_on_close = on_close;
        config.margin_long = config.margin_short = 0;
        configure_pine_strategy(config);
        set_syminfo_session("24x7");
        set_syminfo_timezone("UTC");
        set_syminfo_mintick(0.25);
        set_syminfo_metadata("qty_step", 1);
        fixture_retain_all_events();
    }

    std::uint64_t working(const char* label) const {
        std::uint64_t result = 0;
        link_.standing_orders([&](const auto& order) {
            if (order.id == label) {
                need(result == 0, "ambiguous working order");
                result = order.place;
            }
            return true;
        });
        return result;
    }

    // A cover awaiting an opening can show both levels in one row.
    int projected(const char* label, pf_pending_order_v1_t* first = nullptr) const {
        int count = 0;
        const auto& view = pending_intent_view();
        for (int i = 0; i < view.size(); ++i) {
            pf_pending_order_v1_t row{};
            need(view.copy_v1(i, &row) == 0, "unreadable pending projection");
            if (std::string(row.id) != label) continue;
            if (++count == 1 && first) *first = row;
        }
        return count;
    }

};

struct Checks {
    const char* name;
    bool ok = true;

    template<class A, class B>
    void equal(const char* what, A actual, B expected) {
        if (actual == expected) return;
        std::cerr << "FAIL " << name << ": " << what << " expected " << expected
                  << ", got " << actual << '\n';
        ok = false;
    }
};

template<class Run>
int compare(const char* name, Run run) {
    try {
        Checks checks{name};
        run(checks);
        if (checks.ok) std::cout << "PASS " << name << '\n';
        return checks.ok ? 0 : 1;
    } catch (const std::exception& e) {
        std::cerr << "NOT COMPARED " << name << ": " << e.what() << '\n';
        return 2;
    }
}
} // namespace waiting_exit
