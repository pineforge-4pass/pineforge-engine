// A requested bar can open before the first chart bar that contributes to it.
#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Time = std::int64_t;
constexpr Time hour = 3'600'000, day = 24 * hour;
const Time missing = na<Time>();

enum Site { Off, On, ChosenOff, ChosenOn, Sites };
using Values = std::array<Time, Sites>;

struct Reading {
    Time at, clock;
    Values shown;
};

class Requests final : public source::PineStrategyHost {
public:
    explicit Requests(const std::string& tf) : tf_(tf) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(Off, tf_, input_tf_, false, false);
        register_security_eval(On, tf_, input_tf_, true, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete || id == On) shown_.at(static_cast<std::size_t>(id)) = bar.timestamp;
    }
    void clear_security(int id) override { shown_.at(static_cast<std::size_t>(id)) = missing; }
    void on_source_bar(const Bar& bar) override {
        // Ask for the same period through a timeframe chosen at run time.
        for (const auto site : {ChosenOff, ChosenOn}) {
            auto& cursor = cursors_[static_cast<std::size_t>(site - ChosenOff)];
            if (!cursor)
                cursor.emplace(make_runtime_security_cursor(tf_, site == ChosenOn, false, false, false));
            const auto index = static_cast<std::uint64_t>(reads.size());
            cursor->feed({bar, index, index + 1}, [&](const Bar& requested, bool complete) {
                if (complete || site == ChosenOn) shown_[site] = requested.timestamp;
            }, [] {});
        }
        const auto open = pine_time(bar.timestamp, tf_, "", "", script_tf_, syminfo_.timezone, syminfo_.session);
        reads.push_back({bar.timestamp, open, shown_});
    }
    std::vector<Reading> reads;

private:
    std::string tf_;
    Values shown_{missing, missing, missing, missing};
    std::array<std::optional<source::PineRuntimeSecurityCursor>, 2> cursors_;
};

struct Expected {
    Time at, clock, off, on;
};

bool check(const std::string& name, const std::string& chart, const std::string& tf,
           const std::vector<int>& holidays, const std::vector<Expected>& rows) {
    const auto label = name + ", " + tf + " on " + chart;
    std::vector<Bar> bars;
    for (const auto& row : rows) {
        const double price = 100 + static_cast<double>(bars.size());
        bars.push_back({price, price, price, price, 1, row.at});
    }
    Requests host(tf);
    host.set_syminfo_timezone("America/New_York");
    host.set_syminfo_session(chart == "W" ? "0930-1600" : "1700-1700");
    host.set_syminfo_type(chart == "W" ? "stock" : "cfd");
    for (const auto date : holidays) {
        if (!host.add_session_holiday(date)) {
            std::cerr << "NOT COMPARED " << label << ": expected day off " << date
                      << " accepted, got '" << host.last_error() << "'\n";
            return false;
        }
    }
    host.run(bars.data(), static_cast<int>(bars.size()), chart, chart);
    if (host.last_run_status() || !host.last_error().empty() || host.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << label << ": expected " << rows.size()
                  << " bars, status 0 and no error, got " << host.reads.size() << ", status "
                  << host.last_run_status() << " and '" << host.last_error() << "'\n";
        return false;
    }
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (host.reads[i].at == rows[i].at) continue;
        std::cerr << "NOT COMPARED " << label << ": expected bar " << i << " at "
                  << rows[i].at << ", got " << host.reads[i].at << '\n';
        return false;
    }
    constexpr const char* names[] = {"lookahead off", "lookahead on",
                                     "chosen, lookahead off", "chosen, lookahead on"};
    bool ok = true;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& want = rows[i];
        const auto& got = host.reads[i];
        if (got.clock != want.clock) {
            std::cerr << "FAIL " << label << " at " << got.at << ": expected time(" << tf
                      << ") " << want.clock << ", got " << got.clock << '\n';
            ok = false;
            break;
        }
    }
    for (const auto site : {Off, On, ChosenOff, ChosenOn}) {
        for (std::size_t i = 0; i < rows.size(); ++i) {
            const auto& want = rows[i];
            const auto& got = host.reads[i];
            const auto stamp = site == Off || site == ChosenOff ? want.off : want.on;
            if (got.shown[site] == stamp) continue;
            std::cerr << "FAIL " << label << ", " << names[site] << " at " << got.at
                      << ": expected " << stamp << ", got " << got.shown[site] << '\n';
            ok = false;
            break;
        }
    }
    return ok;
}

// Monday 1 January opens both a week and a month. At 17:00 in New York the
// session of the next day starts, so the two possible labels are 22:00 UTC
// on 31 December and on 1 January. The chart has no bars for Monday.
bool overnight(const std::string& chart, const std::string& tf) {
    constexpr auto jan = native_calendar::native_civil_days(2024, 1, 1);
    const auto first = tf == "W" ? jan - 7 : jan - 31;  // 25 or 1 December
    const auto next = tf == "W" ? jan + 7 : jan + 31;   // 8 January or 1 February
    const auto open = [](Time date) { return date * day - 2 * hour; };
    const auto width = chart == "D" ? day : hour;
    const auto run = [&](const char* name, const std::vector<int>& holidays, Time clock, Time stamp) {
        std::vector<Expected> rows;
        // Begin with a whole December period. Its value stays visible until
        // the last bar on Friday 5 January or Wednesday 31 January.
        Time held = missing;
        for (auto date = first; date <= next; ++date) {
            if (date == jan || (date + 3) % 7 >= 5) continue;
            for (auto at = open(date); at < open(date + 1); at += width) {
                const bool last = at + width == open(date + 1);
                if (last && date == jan - 3) held = open(first);  // Friday 29 December
                if (last && date == (tf == "W" ? jan + 4 : jan + 30)) held = stamp;
                const auto now = date < jan ? open(first) : date == next ? open(next) : clock;
                const auto shown = date < jan || date == next ? now : stamp;
                rows.push_back({at, now, held, shown});
            }
        }
        return check(name, chart, tf, holidays, rows);
    };
    bool ok = run("another date off", {20240704}, open(jan), open(jan));
    ok &= run("Monday off", {20240101}, open(jan + 1), open(jan + 1));
    // Without a list the hours alone name Monday, but the first bar dates the request.
    ok &= run("no list", {}, open(jan), open(jan + 1));
    return ok;
}

// 09:30 in New York was 13:30 UTC until the clocks changed on 6 November.
// November and December both started inside the last week of the previous month.
bool weekly() {
    const auto at = [](int month, int date) {
        const int utc_hour = month == 10 || (month == 11 && date < 6) ? 13 : 14;
        return native_calendar::native_civil_days(2022, month, date) * day + utc_hour * hour + hour / 2;
    };
    const auto oct = at(10, 3), nov = at(11, 1), dec = at(12, 1);
    const std::vector<int> holidays{20221124, 20221226};
    const std::vector<Expected> months{
        // Chart open, time("M"), last closed month, month with lookahead.
        {at(10, 3),  oct, missing, oct},
        {at(10, 10), oct, missing, oct},
        {at(10, 17), oct, missing, oct},
        {at(10, 24), oct, missing, oct},
        {at(10, 31), oct, oct,     oct},
        {at(11, 7),  nov, oct,     nov},
        {at(11, 14), nov, oct,     nov},
        {at(11, 21), nov, oct,     nov},
        {at(11, 28), nov, nov,     nov},
        {at(12, 5),  dec, nov,     dec},
        {at(12, 12), dec, nov,     dec},
        {at(12, 19), dec, nov,     dec},
        {at(12, 27), dec, dec,     dec},
    };
    // Monday 26 December was off, so the last week opens on Tuesday.
    std::vector<Expected> weeks;
    for (const auto& row : months) weeks.push_back({row.at, row.at, row.at, row.at});
    bool ok = check("month across weeks", "W", "M", holidays, months);
    ok &= check("week on its own chart", "W", "W", holidays, weeks);
    return ok;
}
}  // namespace

int main() {
    bool ok = weekly();
    for (const char* chart : {"60", "D"})
        for (const char* tf : {"W", "M"}) ok &= overnight(chart, tf);
    return ok ? 0 : 1;
}
