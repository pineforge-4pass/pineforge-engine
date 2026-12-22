// timeframe.change() on the first bar of a request. No bar lies before it, so nothing has changed
// yet, whichever clock the words of the request read and whichever chart bar it comes on. A script
// can also ask for the times of the bars before the first and behind the last one. The hours, the
// dates and the prices are made up.

#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp minute = 60'000, hour = 60 * minute, day = 24 * hour;

// January 2030: the 1st is a Tuesday, the 14th a Monday. The 32nd is 1 February.
constexpr Stamp date(int of_january) { return 1'893'456'000'000 + (of_january - 1) * day; }

enum class Kind { Plain, Lookahead, Extended };
constexpr const char* names[]{"plain", "lookahead", "extended hours"};
constexpr const char* periods[]{"1D", "1W", "1M"};

// What a script reads on one bar.
struct Read {
    Stamp open;
    bool changed[3]; // the day, the week, the month
};

class Reader final : public source::PineStrategyHost {
public:
    bool lookahead = false;
    Stamp first = 0, last = 0; // of the chart
    std::vector<Read> requests[3], chart;
    std::string wrong; // the first time on the wrong side of its bar

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (int site = 0; site < 3; ++site)
            register_security_eval(site, periods[site], input_tf_, lookahead, false);
    }
    // As converted scripts ask: the bar before the first requested one has no time.
    void evaluate_security(int site, const Bar& bar, bool) override {
        const auto before = pine_time_offset(bar.timestamp, 1, "", "", "", 0, false);
        requests[site].push_back(read(before, bar.timestamp));
        const bool edge = requests[site].size() == 1 || bar.timestamp + 5 * day > last;
        if (edge) look_around(bar.timestamp);
    }
    void on_source_bar(const Bar& bar) override {
        chart.push_back(read(prev_bar_timestamp_, bar.timestamp));
        if (bar.timestamp == first || bar.timestamp == last) look_around(bar.timestamp);
    }
    Read read(Stamp before, Stamp open) const {
        Read result{open, {}};
        for (int i = 0; i < 3; ++i)
            result.changed[i] = tf_change(before, open, periods[i], syminfo_.timezone, syminfo_.session);
        return result;
    }
    void look_around(Stamp open) {
        for (const int bars : {1, -1}) {
            for (const char* period : {"", "1D", "1W", "1M"})
                for (const bool close : {false, true})
                    (void)pine_time_offset(open, bars, period, "", "", 0, close);
            for (const int days : {1, -1}) (void)pine_time_offset(open, bars, "1D", "", "", days, false);
            const auto at = pine_time_offset(open, bars, "", "", "", 0, false);
            if (wrong.empty() && !is_na(at) && (bars > 0 ? at >= open : at <= open))
                wrong = std::to_string(open) + (bars > 0 ? " has before it " : " has behind it ") + std::to_string(at);
        }
    }
};

struct Hours {
    const char* text;
    int open, close; // in hours from the midnight of the trading date
    int outside;     // how many bars the chart has before the opening and after the close
};

struct Days {
    const char* name;
    bool holiday, short_day; // the 21st is a holiday, the 25th ends at noon
    bool cut = false;        // the data begin at 08:00 on the 14th, when the week has begun
};

// The bars of whole trading days, 60 minutes each.
std::vector<Bar> chart_of(const Hours& hours, const Days& days) {
    std::vector<Bar> bars;
    for (const int of_january : {14, 15, 16, 17, 18, 21, 22, 23, 24, 25, 28, 29, 30, 31, 32, 35, 36}) {
        if (days.holiday && of_january == 21) continue;
        const int end = days.short_day && of_january == 25 ? 12 : hours.close + hours.outside;
        for (int at = hours.open - hours.outside; at < end; ++at) {
            if (days.cut && bars.empty() && at < 8) continue;
            const double price = static_cast<double>(bars.size() + 1);
            bars.push_back({price, price, price, price, 1, date(of_january) + at * hour});
        }
    }
    return bars;
}

bool check(const Hours& hours, const Days& days, Kind kind) {
    const auto name = std::string(hours.text) + ", " + days.name + ", " + names[static_cast<int>(kind)];
    const auto bars = chart_of(hours, days);
    Reader host;
    host.lookahead = kind == Kind::Lookahead;
    host.first = bars.front().timestamp;
    host.last = bars.back().timestamp;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(hours.text);
    host.set_syminfo_type("stock");
    // Requests may read from the opening of the 1st on, or else from the first day of the data.
    if (!days.cut)
        host.set_syminfo_metadata("security_range_start_ms", static_cast<double>(date(1) + hours.open * hour));
    bool ok = kind != Kind::Extended || host.set_syminfo_string("session_kind", "extended");
    if (days.holiday) ok = ok && host.add_session_holiday(20300121);
    if (days.short_day) {
        const std::string text(hours.text);
        ok = ok && host.add_session_correction(20300125, (text.substr(0, 5) + "1200").c_str());
    }
    if (ok) host.run(bars.data(), static_cast<int>(bars.size()), "60", "60");
    if (!ok || host.last_run_status() != 0 || !host.last_error().empty() || host.chart.size() != bars.size()) {
        std::cerr << "NOT COMPARED " << name << ": want " << bars.size() << " bars and no error, got "
                  << (ok ? "" : "a refusal, ") << host.chart.size() << " bars and '" << host.last_error()
                  << "'\n";
        return false;
    }
    if (!host.wrong.empty()) {
        std::cerr << "FAIL " << name << ": the bar at " << host.wrong << '\n';
        ok = false;
    }
    // With bars outside the hours only the run itself is checked, not where a period begins.
    if (hours.outside) return ok;

    // Trading dates count from 1970. Weeks begin on a Monday.
    const auto date_of = [&](Stamp open) { return (open + (hours.open < 0 ? -hours.open : 0) * hour) / day; };
    const auto compare = [&](const char* who, int site, const std::vector<Read>& reads) {
        Stamp before = 0, current = 0; // the first readings of one bar repeat with lookahead
        std::size_t seen = 0;
        for (const auto& got : reads) {
            if (!seen || got.open != current) {
                before = current;
                current = got.open;
                ++seen;
            }
            const auto a = date_of(before), b = date_of(current);
            const bool started = seen > 1;
            const bool want[]{started && a != b, started && (a + 3) / 7 != (b + 3) / 7,
                              started && (a < date(32) / day) != (b < date(32) / day)};
            for (int i = 0; i < 3; ++i) {
                // Between requested weeks and months only their own period is compared.
                if (site > 0 && i > 0 && i != site) continue;
                if (got.changed[i] == want[i]) continue;
                std::cerr << "FAIL " << name << ", " << who << ": timeframe.change(\"" << periods[i]
                          << "\") on the bar at " << got.open << " is " << got.changed[i] << ", want " << want[i]
                          << '\n';
                ok = false;
                return;
            }
        }
        if (seen < 2) {
            std::cerr << "NOT COMPARED " << name << ", " << who << ": want two bars or more, got " << seen << '\n';
            ok = false;
        }
    };
    compare("the chart", 0, host.chart);
    compare("the requested day", 0, host.requests[0]);
    compare("the requested week", 1, host.requests[1]);
    // February ends after the data, so only a request that looks ahead has two months. Data that
    // begin on the 14th have no whole January.
    if (kind == Kind::Lookahead && !days.cut) compare("the requested month", 2, host.requests[2]);
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    // By day, overnight, and by day with bars outside the hours.
    for (const Hours& hours : {Hours{"0800-1600", 8, 16, 0}, Hours{"1700-1600", -7, 16, 0},
                               Hours{"0900-1600", 9, 16, 3}})
        for (const Days& days : {Days{"no list", false, false}, Days{"a holiday", true, false},
                                 Days{"a holiday and a short day", true, true},
                                 Days{"a holiday, begun late", true, false, true}})
            for (const Kind kind : {Kind::Plain, Kind::Lookahead, Kind::Extended})
                ok &= check(hours, days, kind);
    return ok ? 0 : 1;
}
