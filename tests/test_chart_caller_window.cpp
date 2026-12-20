#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstdint>
#include <stdexcept>

namespace pineforge::source {

struct ReportSinkEquityTestAccess {
    struct Host final : PineStrategyHost {
        void on_source_bar(const Bar&) override {}
    };

    static std::uint64_t exercise(std::size_t limit) {
        Host host;
        CacheDefaults::NativeWindows windows;
        windows.caller_window_runs = limit;
        CacheDefaults{}.apply_native(host, windows);
        host.pine_security_states_.try_emplace(0);
        host.reset_request_delivery_state();
        const auto body = [&](int index, std::int64_t open, std::int64_t end) {
            NativeDecisionContext context{};
            context.script_interval.open_ms = open;
            context.script_interval.last_traded_close_ms = end;
            context.coordinate.interval_index = index;
            context.coordinate.input_interval_index = index + 1;
            return host.request_body_caller(context);
        };
        for (int i = 0; i < 40960; ++i) {
            const auto caller = body(i, 2 * i, 2 * i + 2);
            if (caller != static_cast<std::uint64_t>(i + 1))
                throw std::runtime_error("chart identity changed");
            if ((i == 4095 || i == 40959) &&
                host.request_chart_callers_.size() != std::min(limit, static_cast<std::size_t>(i + 1)))
                throw std::runtime_error("unexpected chart caller window size");
        }
        if (host.request_chart_caller_for(81918) != 40960 ||
            host.request_chart_caller_for(15) || body(50000, 15, 16) != 40961 ||
            host.request_chart_caller_for(16) != 9 || body(50001, 14, 19) != 8)
            throw std::runtime_error("late open or revision lost its neighbour");
        NativeInputContext input{};
        input.input_index = 50002;
        input.script_interval.open_ms = 14;
        input.script_interval.last_traded_close_ms = 20;
        host.request_input_caller(input);
        {
            PineRequestCallerScope scope(host, 8, 8);
            PineRuntimeSecurityCursor cursor;
            const auto parent = host.request_runtime_parent(cursor);
            if (parent.caller != 8 || parent.open_ms != 14 || parent.close_ms != 20)
                throw std::runtime_error("older parent did not see the revision");
        }
        BrokerStateHashSink sink;
        host.hash_host_extension(sink);
        host.reset_request_delivery_state();
        if (host.request_chart_caller_for(14) || host.request_chart_caller_for(81918))
            throw std::runtime_error("caller survived reset");
        return sink.h;
    }
};

} // namespace pineforge::source

int main() {
    using Access = pineforge::source::ReportSinkEquityTestAccess;
    const auto windowed = Access::exercise(1024);
    if (windowed != Access::exercise(40961))
        throw std::runtime_error("chart caller storage changed the ordered host digest");
}
