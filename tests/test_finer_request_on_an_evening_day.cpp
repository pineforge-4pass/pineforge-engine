// A chart of days that the run joins from hourly rows, on hours with a night that name no days: a trading day
// opens at 15:00 of the date before, and Monday's on Friday. With lookahead on, a finer request shows the bar
// in which the chart bar opens. So every day shows the first four hours of its own evening, also the one that
// opens on Friday, before a weekend without rows.
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Time = std::int64_t;
constexpr Time minute = 60'000, hour = 60 * minute, day = 24 * hour;

struct Reader final : source::PineStrategyHost {
    struct Read {
        Time chart;  // when the chart bar opens
        Bar shown;   // what the request shows on it
    };
    std::vector<Read> reads;

    Reader() {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("Asia/Taipei");
        set_syminfo_session("1500-0500,0845-1345");
    }

private:
    // A generated script keeps two bars of a request, and asks which one to read.
    Bar newest{}, named{};

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "240", input_tf_, true, false);
    }
    void evaluate_security(int request, const Bar& bar, bool) override {
        newest = bar;
        if (current_request_delivery(request).eligible) named = bar;
    }
    void clear_security(int) override { newest = {}; }
    void on_source_bar(const Bar& bar) override {
        const bool reads_named = current_request_read(0).action == source::PineRequestReadAction::Selected;
        reads.push_back({bar.timestamp, reads_named ? named : newest});
    }
};
}  // namespace

int main() {
    // Two weeks of trading days, from Monday, 8 January 2024. A row trades one unit at a price of its own.
    std::vector<Bar> rows;
    std::vector<std::size_t> opens;  // the first row of each trading day
    const auto trade = [&](Time at) {
        const double price = 100 + static_cast<double>(rows.size());
        rows.push_back({price, price, price, price, 1, at});
    };
    for (const int date : {8, 9, 10, 11, 12, 15, 16, 17, 18, 19}) {
        const Time midnight = native_calendar::native_civil_days(2024, 1, date) * day - 8 * hour;
        const bool monday = date == 8 || date == 15;
        opens.push_back(rows.size());
        for (int i = 0; i < 14; ++i) trade(midnight - (monday ? 3 : 1) * day + (15 + i) * hour);
        for (int i = 0; i < 5; ++i) trade(midnight + (8 + i) * hour + 45 * minute);
    }

    Reader host;
    host.run(rows.data(), static_cast<int>(rows.size()), "60", "1D");
    if (host.last_run_status() != 0 || !host.last_error().empty() || host.reads.size() != opens.size()) {
        std::cerr << "NOT COMPARED: expected " << opens.size() << " chart bars and no error, got " << host.reads.size()
                  << ", '" << host.last_error() << "'\n";
        return 1;
    }
    int wrong = 0;
    for (std::size_t i = 0; i < opens.size(); ++i) {
        const Bar &first = rows[opens[i]], &last = rows[opens[i] + 3];
        const auto& [chart, shown] = host.reads[i];
        if (chart != first.timestamp) {
            std::cerr << "NOT COMPARED: chart bar " << i << " opens at " << chart << ", expected " << first.timestamp << '\n';
            return 1;
        }
        if (shown.timestamp == first.timestamp && shown.open == first.open && shown.close == last.close) continue;
        std::cerr << "FAIL chart bar " << i << ", which opens at " << chart << ": expected the bar of " << first.timestamp
                  << " from " << first.open << " to " << last.close << ", got the bar of " << shown.timestamp << " from "
                  << shown.open << " to " << shown.close << '\n';
        ++wrong;
    }
    if (!wrong) std::cout << "every day shows the first bar of its own evening\n";
    return wrong ? 1 : 0;
}
