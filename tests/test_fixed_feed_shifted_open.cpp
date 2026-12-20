#include <pineforge/native_host.hpp>

#include <cstdint>
#include <exception>
#include <iostream>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60000;
constexpr std::int64_t open = 1704067200000LL + 9 * 60 * minute;

class Host final : public NativeStrategyHost {
public:
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}

    bool read_hour() {
        set_syminfo_session("0900-1200");
        const Bar hourly{100, 110, 90, 101, 2, open + 60 * minute};
        if (!set_native_security_feed("60", &hourly, 1)) return false;
        const auto listed = open + 5 * minute;
        daily_stamp_calendar_ = {{listed, open + 180 * minute}};
        register_security_eval(0, "60", "7");
        Bar input{10, 14, 8, 12, 1, open + 30 * minute};
        prepare_native_security_feeds(&input, 1);
        auto& state = security_eval_states_.at(0);
        input.timestamp = listed;
        return native_fixed_security_clock(state) && substitute_native_security_bar(state, input)
            && input.timestamp == listed && input.open == hourly.open && input.high == hourly.high
            && input.low == hourly.low && input.close == hourly.close && input.volume == hourly.volume;
    }
};
}

int main() {
    try {
        if (Host{}.read_hour()) return 0;
        std::cerr << "Expected the 10:00 feed bar in the 09:05 bucket\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
