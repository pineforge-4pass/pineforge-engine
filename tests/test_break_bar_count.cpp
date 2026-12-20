#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;
namespace nc = pineforge::native_calendar;
constexpr std::int64_t minute = 60'000;
constexpr std::int64_t midnight = 4 * 24 * 60 * minute;

constexpr std::int64_t stamp(int hhmm) {
    return midnight + (hhmm / 100 * 60 + hhmm % 100) * minute;
}

struct Cell {
    int open, end;
    int resume = 0;
};

struct Requests final : source::PineStrategyHost {
    Bar current[2]{};
    std::vector<Bar> chart, off, on;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "75", input_tf_, false, false);
        register_security_eval(1, "75", input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) current[id] = bar;
    }
    void on_source_bar(const Bar& bar) override {
        chart.push_back(bar);
        off.push_back(current[0]);
        on.push_back(current[1]);
    }
};

bool same(const Bar& a, const Bar& b) {
    return a.timestamp == b.timestamp && a.open == b.open && a.high == b.high
        && a.low == b.low && a.close == b.close && a.volume == b.volume;
}

std::ostream& show(std::ostream& out, const Bar& b) {
    return out << b.timestamp << " OHLCV " << b.open << ' ' << b.high << ' '
               << b.low << ' ' << b.close << ' ' << b.volume;
}

bool day(const char* hours, std::initializer_list<Cell> cells) {
    const auto calendar = nc::parse_session(hours, "UTC");
    const auto frame = nc::parse_timeframe("75");
    if (!calendar || !frame) {
        std::cerr << "NOT COMPARED " << hours << ": expected calendar/frame 1/1, got "
                  << bool(calendar) << '/' << bool(frame) << '\n';
        return false;
    }
    bool ok = true;
    std::vector<Bar> bars;
    for (const auto& cell : cells) {
        const auto first = stamp(cell.open), last = stamp(cell.end);
        const auto check = [&](int point) {
            const auto t = stamp(point);
            const auto slot = nc::interval_containing(*calendar, *frame, t);
            if (!slot) {
                std::cerr << "NOT COMPARED " << hours << " at " << point
                          << ": expected interval " << first << '-' << last << ", got none\n";
                return false;
            }
            const auto open = session_intraday_bucket_open_ms(t, 75 * 60, "UTC", hours);
            const auto end = session_intraday_bucket_end_ms(t, 75 * 60, "UTC", hours);
            if (open == first && end == last && slot->open_ms == first
                && slot->next_period_open_ms == last) return true;
            std::cerr << "FAIL " << hours << " at " << point << ": expected " << first << '-'
                      << last << ", got grid " << open << '-' << end << ", calendar "
                      << slot->open_ms << '-' << slot->next_period_open_ms << '\n';
            return false;
        };
        ok &= check(cell.open);
        if (cell.resume) ok &= check(cell.resume);
        // Each supplied chart bar has its own price: 10, 20, ... in both requests.
        const double p = 10.0 * (bars.size() + 1);
        bars.push_back({p, p + 2, p - 2, p + 1, 10 * p, first});
    }
    Requests host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(hours);
    host.run(bars.data(), static_cast<int>(bars.size()), "75", "75");
    if (!host.last_error().empty() || host.chart.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << hours << ": expected " << bars.size()
                  << " bars without error, got " << host.chart.size() << ", '"
                  << host.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < bars.size(); ++i) {
        if (!same(bars[i], host.chart[i])) {
            show(std::cerr << "NOT COMPARED " << hours << ": expected chart ", bars[i]);
            show(std::cerr << ", got ", host.chart[i]) << '\n';
            return false;
        }
        for (const auto* reads : {&host.off, &host.on}) {
            if (same(bars[i], (*reads)[i])) continue;
            std::cerr << "FAIL " << hours << " lookahead " << (reads == &host.off ? "off" : "on");
            show(std::cerr << ": expected ", bars[i]);
            show(std::cerr << ", got ", (*reads)[i]) << '\n';
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    // A sets the clock; U counts the break even when the next label falls inside it.
    bool ok = day("0930-1200A0900E0920-1206U1300-1600E1300-1611", {
        {930, 1015},        // max(09:00, 09:30) to 09:00 + 75
        {1015, 1130},       // 10:15 + 75
        {1130, 1245},       // 11:30 + 75
        {1245, 1400, 1300}, // 12:45 + 75, including the 13:00 reopen
        {1400, 1515},       // 14:00 + 75
        {1515, 1611},       // min(15:15 + 75, 16:11)
    });
    ok &= day("0900-1130E0900-1137U1230-1531", {
        {900, 1015},        // 09:00 + 75
        {1015, 1137},       // 10:15 + 75 + 7 extended minutes
        {1130, 1137},       // 11:30 + 7; no assignment of trades at the reopen
        {1245, 1400},       // 09:00 + 3 * 75 to 12:45 + 75
        {1400, 1515},       // 14:00 + 75
        {1515, 1531},       // min(15:15 + 75, 15:31)
    });
    // S pauses the count until trading resumes.
    ok &= day("0930-1130E0925-1131S1300-1500E1300-1501", {
        {930, 1045},        // 09:30 + 75
        {1045, 1330, 1300}, // 45 before lunch + 30 after: 13:00 + (75 - 45)
        {1330, 1445},       // 13:30 + 75
        {1445, 1501},       // min(14:45 + 75, 15:01)
    });
    return ok ? 0 : 1;
}
