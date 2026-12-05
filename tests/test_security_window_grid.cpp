#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using pineforge::Bar;
namespace source = pineforge::source;

constexpr std::int64_t kMinute = 60000;
constexpr std::int64_t kTuesday = 1704153600000LL;  // 2024-01-02 at midnight UTC

// Wall times in HHMM form, with hours 24 and up on the following date.
constexpr int kOpens[] = {
    1725, 1825, 1925, 2025, 2125, 2225, 2325, 2425, 2525, 2625, 2725, 2825,
    3245, 3345, 3445, 3545, 3645,
};

std::int64_t stamp(int date, int hhmm) {
    return kTuesday + (date * 1440 + hhmm / 100 * 60 + hhmm % 100 - 480) * kMinute;
}

class SecurityGridProbe final : public source::PineStrategyHost {
public:
    SecurityGridProbe() {
        set_syminfo_timezone("Etc/GMT-8");
        set_syminfo_session("1725-0500,0845-1345:23456");
        set_syminfo_type("futures");
        source::PineStrategyConfig config{};
        config.src_series_active = false;
        configure_pine_strategy(config);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "60", input_tf_, false, false);
    }

    void evaluate_security(int sec_id, const Bar& bar, bool is_complete) override {
        if (sec_id == 0 && is_complete) opens.push_back(bar.timestamp);
    }

    void on_source_bar(const Bar&) override {}

    std::vector<std::int64_t> opens;
};

struct Result {
    std::string expected;
    std::string observed;
};

Result run_request() {
    std::vector<Bar> chart;
    std::vector<std::int64_t> expected;
    for (int date = 0; date < 3; ++date) {
        const auto append_window = [&](int open, int close) {
            for (auto t = stamp(date, open); t < stamp(date, close); t += 15 * kMinute)
                chart.push_back(Bar{100, 100, 100, 100, 1, t});
        };
        append_window(1725, 2900);
        append_window(3245, 3745);
        for (const int open : kOpens) expected.push_back(stamp(date, open));
    }
    SecurityGridProbe probe;
    probe.run(chart.data(), static_cast<int>(chart.size()), "15", "15");
    if (!probe.last_error().empty())
        return {"completed chart run", "NOT COMPARED: " + probe.last_error()};
    for (std::size_t i = 0; i < std::min(expected.size(), probe.opens.size()); ++i) {
        if (probe.opens[i] != expected[i])
            return {"requested open " + std::to_string(expected[i]),
                    std::to_string(probe.opens[i])};
    }
    if (probe.opens.size() != expected.size())
        return {"completed requests " + std::to_string(expected.size()),
                "NOT COMPARED: completed requests " + std::to_string(probe.opens.size())};
    return {};
}

}  // namespace

int main() {
    auto result = run_request();
    if (result.expected.empty()) {
        std::printf("ROW security_a_15m_to_60m PASS\n");
        return 0;
    }
    for (char& ch : result.observed)
        if (ch == '\n' || ch == '\r') ch = ' ';
    std::printf("ROW security_a_15m_to_60m FAIL \"%s\" \"%s\"\n",
                result.expected.c_str(), result.observed.c_str());
    return 1;
}
