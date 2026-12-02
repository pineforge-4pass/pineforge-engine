#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#ifndef PINEFORGE_HAS_AUX_SECURITY_FEED_V1
#error "the auxiliary routing test requires the auxiliary feed"
#endif

namespace {
using namespace pineforge;

struct RowResult {
    std::string expected;
    std::string observed;
};

#define CHECK(condition, expected, observed) do { \
    if (!(condition)) return {expected, observed}; \
} while (0)

constexpr int wall_minute(int hour, int minute) {
    return hour * 60 + minute;
}

constexpr std::int64_t kTuesday = 1704153600000LL; // 2024-01-02 at midnight UTC
constexpr std::int64_t kMinute = 60000;
constexpr int kChartMinutes = 15;
constexpr int kWednesday = 24 * 60;
constexpr int kNightOpen = wall_minute(17, 25);
constexpr int kNightClose = kWednesday + wall_minute(5, 0);
constexpr int kDayOpen = kWednesday + wall_minute(8, 45);
constexpr int kDayClose = kWednesday + wall_minute(13, 45);
constexpr char kSplitSession[] = "1725-0500,0845-1345:23456";
constexpr char kSharedSession[] = "1500-0500,0845-1345:23456";
constexpr char kUnmapped[] =
    "auxiliary request.security bar does not map to a native chart bar";

struct RouteCase {
    const char* name;
    const char* session;
    const char* zone;
    int utc_offset;
    int night_open;
    bool with_day;
    bool interior_hole;
};

struct Feeds {
    std::vector<Bar> chart;
    std::vector<Bar> finer;
};

std::int64_t timestamp(int minute, int utc_offset) {
    return kTuesday + (minute - utc_offset) * kMinute;
}

Bar make_bar(int minute, int utc_offset) {
    return {100.0, 101.0, 99.0, 100.0, 1.0, timestamp(minute, utc_offset)};
}

void append_window(Feeds& feeds, int open, int close, int utc_offset,
                   bool interior_hole = false) {
    for (int minute = open; minute < close; minute += kChartMinutes) {
        if (interior_hole
            && (minute == wall_minute(18, 10) || minute == wall_minute(18, 25))) {
            continue;
        }
        feeds.chart.push_back(make_bar(minute, utc_offset));
    }
    for (int minute = open; minute < close; ++minute) {
        feeds.finer.push_back(make_bar(minute, utc_offset));
    }
}

class AuxRouteProbe final : public source::PineStrategyHost {
public:
    AuxRouteProbe(const char* session, const char* zone) {
        set_syminfo_timezone(zone);
        set_syminfo_session(session);
        set_syminfo_type("crypto");
        source::PineStrategyConfig config;
        config.initial_capital = 10000.0;
        config.default_qty_type = static_cast<int>(QtyType::FIXED);
        config.default_qty_value = 1.0;
        config.pyramiding = 1;
        config.src_series_active = false;
        configure_pine_strategy(config);
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "60", input_tf_, false, false);
    }

    void evaluate_security(int sec_id, const Bar&, bool is_complete) override {
        if (sec_id == 0 && is_complete) ++completed;
    }

    void on_source_bar(const Bar&) override {
        if (captured) return;
        chart_begin = aux_security_chart_begin_;
        chart_end = aux_security_chart_end_;
        captured = true;
    }

    bool captured = false;
    std::size_t completed = 0;
    std::vector<std::size_t> chart_begin;
    std::vector<std::size_t> chart_end;
};

std::string slice_text(std::size_t index, std::size_t begin, std::size_t end) {
    return "chart bar " + std::to_string(index) + " slice ["
        + std::to_string(begin) + ", " + std::to_string(end) + ")";
}

RowResult run_case(const RouteCase& row) {
    Feeds feeds;
    append_window(feeds, row.night_open, kNightClose, row.utc_offset, row.interior_hole);
    if (row.with_day) append_window(feeds, kDayOpen, kDayClose, row.utc_offset);

    AuxRouteProbe probe(row.session, row.zone);
    const int attached = strategy_set_aux_security_feed(
        static_cast<pf_strategy_t>(&probe), reinterpret_cast<const pf_bar_t*>(feeds.finer.data()),
        static_cast<int>(feeds.finer.size()), "1");
    CHECK(attached == 0, "feed setter returns 0", std::to_string(attached));
    probe.run(feeds.chart.data(), static_cast<int>(feeds.chart.size()), "15", "15");

    const auto& error = probe.last_error();
    if (row.interior_hole) {
        CHECK(error.find(kUnmapped) != std::string::npos, kUnmapped, error.empty() ? "no error" : error);
        CHECK(!probe.captured, "no chart callback", "chart callback reached");
        CHECK(probe.completed == 0, "0 completed request bars", std::to_string(probe.completed));
        return {};
    }
    CHECK(error.empty(), "no error", error);
    CHECK(probe.captured, "first chart callback reached", "no chart callback");
    CHECK(probe.chart_begin.size() == feeds.chart.size() && probe.chart_end.size() == feeds.chart.size(),
          "both range sizes " + std::to_string(feeds.chart.size()),
          "range sizes " + std::to_string(probe.chart_begin.size()) + ", "
              + std::to_string(probe.chart_end.size()));

    const auto short_open = timestamp(kWednesday + wall_minute(4, 55), row.utc_offset);
    std::size_t next = 0;
    for (std::size_t i = 0; i < feeds.chart.size(); ++i) {
        const std::size_t end = next + (feeds.chart[i].timestamp == short_open ? 5 : kChartMinutes);
        // These exact slices put 08:55 into 08:45 and 09:05 into 09:00.
        CHECK(probe.chart_begin[i] == next && probe.chart_end[i] == end,
              slice_text(i, next, end), slice_text(i, probe.chart_begin[i], probe.chart_end[i]));
        next = end;
    }
    CHECK(next == feeds.finer.size(), "routed minutes " + std::to_string(feeds.finer.size()),
          "routed minutes " + std::to_string(next));
    CHECK(probe.completed > 0, "at least one completed request bar", std::to_string(probe.completed));
    return {};
}

} // namespace

int main() {
    const RouteCase rows[] = {
        {"two_windows_route_utc", kSplitSession, "UTC", 0, kNightOpen, true, false},
        {"two_windows_route_utc_plus_8", kSplitSession, "Etc/GMT-8", 8 * 60, kNightOpen, true, false},
        {"night_window_only", kSplitSession, "UTC", 0, kNightOpen, false, false},
        {"interior_hole_refused", kSplitSession, "UTC", 0, kNightOpen, false, true},
        {"shared_grid_market", kSharedSession, "UTC", 0, wall_minute(15, 0), true, false},
    };
    int exit_code = 0;
    for (const auto& row : rows) {
        auto result = run_case(row);
        if (result.expected.empty()) {
            std::printf("ROW %s PASS\n", row.name);
        } else {
            for (char& ch : result.observed) {
                if (ch == '\n' || ch == '\r') ch = ' ';
            }
            std::printf("ROW %s FAIL \"%s\" \"%s\"\n",
                        row.name, result.expected.c_str(), result.observed.c_str());
            exit_code = 1;
        }
    }
    return exit_code;
}
