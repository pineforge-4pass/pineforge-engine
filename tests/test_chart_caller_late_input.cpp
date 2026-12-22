// SPDX-License-Identifier: Apache-2.0
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

namespace pineforge::source {
struct ReportSinkEquityTestAccess {
    static constexpr std::int64_t start = 1'704'067'200'000, minute = 60'000;
    static constexpr int count = 40;
    struct Host final : PineStrategyHost {
        int bodies = 0;
        void configure_security_evaluators() override {
            security_eval_states_.clear();
            register_security_eval(0, "5", input_tf_, false);
        }
        void evaluate_security(int, const Bar&, bool) override {}
        void on_source_bar(const Bar&) override { ++bodies; }
        const auto& hashes() const { return broker_state_hashes_; }
    };

    template<class Bars>
    static auto exercised(const Bars& bars, int) -> decltype(bars.retired_charts() > 0) {
        return bars.retired_charts() > 0;
    }
    template<class Bars>
    static bool exercised(const Bars& bars, long) {
        return bars.runs.size() && !bars.runs.resident_bytes();
    }

    static bool begin(Host& host, const std::vector<Bar>& tape, std::size_t window) {
        CacheDefaults::NativeWindows limits;
        limits.caller_window_runs = window;
        CacheDefaults{}.apply_native(host, limits);
        host.set_syminfo_timezone("UTC");
        host.set_syminfo_session("24x7");
        host.set_broker_state_hash_recording(true);
        const bool started = host.stream_begin(tape.data(), count, "1", "1");
        const auto& bars = host.request_caller_ids_.bars();
        if (started && host.bodies == count && host.hashes().size() == count && bars
            && exercised(*bars, 0) == (window == 4)) return true;
        std::cerr << "NOT COMPARED window=" << window << " started=" << started << "/1 error='"
                  << host.last_error() << "'/'' bodies=" << host.bodies << '/' << count
                  << " hashes=" << host.hashes().size() << '/' << count << " history="
                  << bool(bars) << "/1 retired or spilled=" << (bars && exercised(*bars, 0))
                  << '/' << (window == 4) << '\n';
        return false;
    }

    static bool check() {
        std::vector<Bar> tape;
        for (int i = 0; i < count; ++i)
            tape.push_back({100, 101, 99, 100, 1, start + (i + i / 3) * minute});
        Host small, wide;
        if (!begin(small, tape, 4) || !begin(wide, tape, 256)) return false;
        for (int i = 0; i < count; ++i) {
            if (small.hashes()[i] != wide.hashes()[i]) {
                std::cerr << "FAIL warmup bar " << i << " hash " << small.hashes()[i]
                          << '/' << wide.hashes()[i] << '\n';
                return false;
            }
        }
        const auto old = tape[1].timestamp;
        const auto original = wide.request_chart_caller_for(old);
        if (!original) {
            std::cerr << "NOT COMPARED reference caller 0/>0\n";
            return false;
        }
        const auto compare = [&](const char* step, std::int64_t open) {
            const auto a = small.request_chart_caller_for(open);
            const auto b = wide.request_chart_caller_for(open);
            const auto x = small.broker_state_hash(), y = wide.broker_state_hash();
            if (a && a == b && (open != old || a == original) && x == y) return true;
            std::cerr << "FAIL " << step << " caller " << a << '/' << b
                      << " original " << original << " hash " << x << '/' << y << '\n';
            return false;
        };
        // Deliver the callback directly. The feed itself orders its timestamps.
        // A carried body still binds a caller before the scheduler ignores it.
        const auto body = [&](std::int64_t open, int index) {
            NativeDecisionContext ctx{};
            ctx.coordinate.open_ms = ctx.script_bar_open_ms = ctx.sub_bar_open_ms = open;
            ctx.script_interval.open_ms = open;
            ctx.script_interval.last_traded_close_ms = open + minute;
            ctx.coordinate.input_interval_index = 1;
            ctx.coordinate.interval_index = index;
            ctx.is_terminal_sub_bar = true;
            for (auto* host : {&small, &wide}) host->on_native_bar({100, 101, 99, 100, 1, open}, ctx);
        };
        body(old, 7);
        if (!compare("earlier body", old)) return false;
        NativeInputContext input{};
        input.input_index = 1;
        input.input_interval.open_ms = input.script_interval.open_ms = old;
        input.script_interval.last_traded_close_ms = old;
        const auto a = small.request_input_caller(input);
        const auto b = wide.request_input_caller(input);
        if (!a || a != b || a != original + 1) {
            std::cerr << "FAIL earlier input caller " << a << '/' << b << " expected " << original + 1 << '\n';
            return false;
        }
        if (!compare("earlier input", old)) return false;
        const auto gap = start + 3 * minute;
        body(gap, 41);
        if (!compare("insert before prefix end", gap)) return false;
        body(old, 1);
        if (!compare("second revision", old)) return false;
        const bool first = small.stream_end(false), second = wide.stream_end(false);
        if (!first || !second) {
            std::cerr << "NOT COMPARED stream end " << first << "/1 and " << second << "/1\n";
            return false;
        }
        return compare("end", old);
    }
};
} // namespace pineforge::source

int main() {
    return pineforge::source::ReportSinkEquityTestAccess::check() ? 0 : 1;
}
