#include <pineforge/pineforge.h>
#include <pineforge/selected_window.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {
constexpr std::int64_t day = 86'400'000;
constexpr std::int64_t monday = 4 * day;

struct Chart final : source::PineStrategyHost {
    struct Row {
        Bar bar;
        int index, last;
        bool terminal;
    };
    std::vector<Row> rows;

    void on_source_bar(const Bar& bar) override {
        rows.push_back({bar, pine_bar_index(), pine_last_bar_index(), barstate_islast_});
    }
};

// Every price history stops on Wednesday. Only the exchange schedule can
// say whether any more sessions belong to that week. It lists every session,
// or the days off beside the usual hours.
bool selected_tail(int next_session, int expected, bool every_session) {
    Chart chart;
    chart.set_syminfo_timezone("UTC");
    chart.set_syminfo_session("0000-0000:23456");
    std::vector<Bar> bars;
    std::vector<std::pair<std::int64_t, std::int64_t>> dates;
    for (int i = 0; i <= 21; ++i) {
        if (i % 7 >= 5 || (i > 16 && i < next_session)) continue;
        const auto open = monday + i * day;
        dates.emplace_back(open, open + day);
        if (i > 16) continue;
        const double p = 100 + i;
        bars.push_back({p, p, p, p, 1, open});
    }
    pf_selected_window_config_v1 window{};
    window.struct_size = sizeof window;
    window.version = 1;
    window.start_ms = monday;
    window.end_ms = monday + 21 * day;
    const auto handle = static_cast<pf_strategy_t>(&chart);
    const char* form = every_session ? " (every session)" : " (days off)";
    bool listed = !every_session || chart.set_symbol_calendar(std::move(dates));
    // Session 0 is Monday, 1970-01-05, so 17 and 18 are Thursday and Friday.
    for (int i = 17; !every_session && i <= 18 && i < next_session; ++i)
        listed = chart.add_session_holiday(19700105 + i) && listed;
    if (!listed || strategy_set_selected_window_v1(handle, &window) != 0) {
        std::cerr << "NOT COMPARED: expected calendar and window admission, got rejection" << form << '\n';
        return false;
    }
    chart.run(bars.data(), static_cast<int>(bars.size()), "1D", "1W", false);
    if (!chart.last_error().empty() || chart.rows.size() != static_cast<std::size_t>(expected)) {
        std::cerr << "FAIL callback count; rows NOT COMPARED for next session " << next_session << form
                  << ": expected " << expected
                  << " callbacks, got " << chart.rows.size() << " " << chart.last_error() << '\n';
        return false;
    }
    for (int i = 0; i < expected; ++i) {
        const auto& row = chart.rows[i];
        if (row.bar.timestamp != monday + 7 * i * day || row.bar.close != (i == 2 ? 116 : 104 + 7 * i)
            || row.index != i || row.last != expected - 1 || row.terminal != (i == expected - 1)) {
            std::cerr << "FAIL next session " << next_session << form << " weekly row " << i << '\n';
            return false;
        }
    }
    return true;
}
} // namespace

int main() {
    bool ok = true;
    for (const bool every_session : {true, false}) {
        ok &= selected_tail(17, 2, every_session);
        ok &= selected_tail(18, 2, every_session);
        ok &= selected_tail(21, 3, every_session);
    }
    return ok ? 0 : 1;
}
