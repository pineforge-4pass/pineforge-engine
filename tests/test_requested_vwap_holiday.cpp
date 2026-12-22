#include <pineforge/na.hpp>
#include <pineforge/native_calendar.hpp>
#include <pineforge/session_time.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <vector>

namespace {
using namespace pineforge;
using Stamp = std::int64_t;
constexpr Stamp step = 15 * 60'000;
constexpr Stamp day = 96 * step;
constexpr Stamp monday = native_calendar::native_civil_days(2024, 1, 8) * day + 36 * step;
constexpr Stamp thursday = monday + 3 * day;
constexpr char key[] = "0";

struct Host final : source::PineStrategyHost {
    struct Reading {
        Stamp bar, daily, date;
        double value;
    };
    std::vector<Reading> rows;
    ta::VWAP vwap;

    void configure_security_evaluators() override {
        register_security_eval(0, key, "15", input_tf_, false, false, false);
    }
    void evaluate_security(int site, const Bar& bar, bool complete) override {
        if (site != 0 || !complete) return;
        const auto& zone = syminfo_.timezone;
        const auto& hours = syminfo_.session;
        const auto calendar = native_calendar::parse_session(hours, zone);
        rows.push_back({bar.timestamp,
                        pine_time(bar.timestamp, "D", "", "", session_timeframe(), zone, hours),
                        calendar ? native_calendar::session_day_ordinal(*calendar, bar.timestamp).value_or(-1) : -1,
                        vwap.compute(bar.close, bar.volume, bar.timestamp, zone, hours)});
    }
    void on_source_bar(const Bar&) override {}
};

bool check(const char* name, bool short_wednesday, bool holiday, bool corrected = false) {
    std::vector<Bar> bars;
    std::vector<Stamp> ends;
    for (int d = 0; d < 5; ++d) {
        const int slots = short_wednesday && d == 2 ? 2 : 4;
        for (int slot = 0; slot < slots; ++slot) {
            const Stamp t = monday + d * day + slot * step;
            const double p = 10.0 * (d + 1) + 2 * slot;
            bars.push_back({p, p, p, p, slot == 1 ? 2.0 : 1.0, t});
            ends.push_back(t + step);
        }
    }

    Host host;
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(corrected ? "0900-1000:23456" : "24x7");
    const int n = static_cast<int>(bars.size());
    // Derived, not measured: matching hours do not transfer the chart's Tuesday holiday to the request.
    if ((corrected && !host.add_session_holiday(20240109))
        || !host.set_symbol_facts(key, "timezone", "UTC")
        || !host.set_symbol_facts(key, "trading_hours", "0900-1000:23456")
        || (holiday && !host.set_symbol_facts(key, "session_holidays", "20240110"))
        || (corrected && !host.set_symbol_facts(key, "session_corrections", "20240110=0845-0930"))
        || !host.set_symbol_feed(key, "15", bars.data(), ends.data(), n)) {
        std::fprintf(stderr, "%s NOT COMPARED: expected accepted setup, got '%s'\n",
                     name, host.last_error().c_str());
        return false;
    }
    host.run(bars.data(), n, "15", "15");
    const auto& rows = host.rows;
    if (host.last_run_status() || !host.last_error().empty() || rows.size() != bars.size()) {
        std::fprintf(stderr, "%s NOT COMPARED: expected 0/no error/%d bars, got %d/'%s'/%zu\n",
                     name, n, host.last_run_status(), host.last_error().c_str(), rows.size());
        return false;
    }
    bool ok = true;
    for (std::size_t i = 0; i < rows.size(); ++i) {
        const auto& row = rows[i];
        if (row.bar != bars[i].timestamp) {
            std::fprintf(stderr, "%s NOT COMPARED: bar %zu expected %lld, got %lld\n", name, i,
                         static_cast<long long>(bars[i].timestamp), static_cast<long long>(row.bar));
            return false;
        }
        if (is_na(row.daily) || is_na(row.value)) {
            std::fprintf(stderr, "%s FAIL bar %zu: expected a day and VWAP, got %lld and %.17g\n",
                         name, i, static_cast<long long>(row.daily), row.value);
            ok = false;
        }
        // Prices strictly increase and all weights are positive. Only a fresh sum equals the close.
        const bool restart = row.value == bars[i].close;
        const bool change = i == 0 || row.daily != rows[i - 1].daily;
        const auto open = row.bar - (row.bar - monday) % day;
        const bool joined = holiday && !corrected;
        const auto wednesday = thursday - day;
        // Derived from the recorded rule that a trading day opens with its first piece that has bars:
        // Thursday's day opens with Wednesday's holiday piece, on the bars of both.
        const auto stamp = joined && open == thursday ? wednesday
            : corrected && open == wednesday ? open - step : open;
        const auto date = (joined && open == wednesday ? thursday : open) / day;
        const bool expected = row.bar == open && !(joined && row.bar == thursday);
        if (row.daily != stamp || row.date != date || restart != change || change != expected) {
            std::fprintf(stderr, "%s FAIL bar %zu: expected D %lld date %lld start %d, got %lld date %lld change %d, VWAP restart %d\n",
                         name, i, static_cast<long long>(stamp), static_cast<long long>(date), expected,
                         static_cast<long long>(row.daily), static_cast<long long>(row.date), change, restart);
            ok = false;
        }
        // Thursday 09:45: (30 + 2*32 + 40 + 2*42 + 44 + 46) / (3 + 5) = 308/8 = 38.5.
        // With a separate Wednesday, Thursday alone gives 214/5.
        const double last = joined ? 38.5 : 214.0 / 5;
        if (row.bar == thursday + 3 * step && row.value != last) {
            std::fprintf(stderr, "%s FAIL bar %zu: expected VWAP %.17g, got %.17g\n",
                         name, i, last, row.value);
            ok = false;
        }
    }
    return ok;
}
}  // namespace

int main() {
    // Measured: Wednesday's holiday piece belongs to Thursday, so the two days share one sum.
    bool ok = check("listed holiday", true, true);
    // Derived, not measured: a short day without a listing keeps its own sum.
    ok &= check("short day", true, false);
    ok &= check("ordinary week", false, false);
    // Measured: corrected Wednesday opens at 08:45, starts at 30 and ends at (30+2*32)/3; Thursday starts at 40.
    ok &= check("holiday with corrected hours", true, true, true);
    return ok ? 0 : 1;
}
