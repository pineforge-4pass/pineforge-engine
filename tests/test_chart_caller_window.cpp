// A run keeps the numbers of the last two bars of its chart. A bar that takes its number late
// still stands before the ones behind it, and a request sees the end that its bar was given last.
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <stdexcept>

namespace pineforge::source {

struct ReportSinkEquityTestAccess {
    struct Host final : PineStrategyHost {
        void on_source_bar(const Bar&) override {}
    };

    static void exercise() {
        Host host;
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
        constexpr int bars = 40960;
        for (int i = 0; i < bars; ++i) {
            if (body(i, 2 * i, 2 * i + 2) != static_cast<std::uint64_t>(i + 1))
                throw std::runtime_error("chart identity changed");
            if (host.request_chart_callers_.size() > 2)
                throw std::runtime_error("a bar gone by kept its row");
        }
        constexpr std::int64_t last = 2 * (bars - 1);
        constexpr std::uint64_t late = bars + 1;
        if (host.request_chart_caller_for(last) != bars || host.request_chart_caller_for(last - 2) != bars - 1)
            throw std::runtime_error("the last two bars have no numbers");
        if (host.request_chart_caller_for(last - 1) || body(50000, last - 1, last) != late ||
            host.request_chart_caller_for(last) != bars || host.request_chart_caller_for(last - 2) ||
            body(50001, last - 1, last + 3) != late)
            throw std::runtime_error("late open or revision lost its neighbour");
        NativeInputContext input{};
        input.input_index = 50002;
        input.script_interval.open_ms = last - 1;
        input.script_interval.last_traded_close_ms = last + 4;
        host.request_input_caller(input);
        {
            PineRequestCallerScope scope(host, late, late);
            PineRuntimeSecurityCursor cursor;
            const auto parent = host.request_runtime_parent(cursor);
            if (parent.caller != late || parent.open_ms != last - 1 || parent.close_ms != last + 4)
                throw std::runtime_error("older parent did not see the revision");
        }
        host.reset_request_delivery_state();
        if (host.request_chart_caller_for(last - 1) || host.request_chart_caller_for(last))
            throw std::runtime_error("caller survived reset");
    }
};

} // namespace pineforge::source

int main() {
    pineforge::source::ReportSinkEquityTestAccess::exercise();
}
