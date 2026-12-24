#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

// "The symbol's lists give the close of the days they name" (TimeframeAggregator::close_ahead).
// That holds for a requested bar whose last row never came, too, whether the run lists all of
// its trading days or only this date. Tuesday closes at 13:00, and nothing trades from 12:45 on.
// The day and the two requested bars that it cuts end with the chart bar of 12:30 all the same.
// Over history the next row shows that they are over. A live run has only the lists for it.
// The hours, the dates and the prices are made up.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, day = 1440 * minute;
constexpr Stamp monday = native_calendar::native_civil_days(2030, 1, 7) * day;  // UTC
constexpr Stamp opens = 570 * minute, early = 780 * minute, closes = 960 * minute;

constexpr const char* requests[]{"120", "240", "D"};
constexpr std::size_t count = std::size(requests);
// The last trade that each request shows: made before the run, and then made by the script.
using Read = std::array<double, 2 * count>;

// Rows of 15 minutes. Their price counts them: Monday has 1 to 26, Tuesday 27 to 39, and
// Wednesday's first hour 40 to 43.
constexpr std::size_t monday_rows = 26, tuesday_rows = 13;
std::vector<Bar> rows_of_three_days() {
    std::vector<Bar> rows;
    const Stamp ends[]{closes, early - 15 * minute, opens + 60 * minute};
    for (int date = 0; date < 3; ++date)
        for (Stamp time = opens; time < ends[date]; time += 15 * minute) {
            const double price = static_cast<double>(rows.size() + 1);
            rows.push_back({price, price, price, price, 1, monday + date * day + time});
        }
    return rows;
}

struct Chart final : source::PineStrategyHost {
    const std::vector<Bar>& rows;
    const bool live;
    std::vector<Read> reads;  // by chart bar

    Chart(const std::vector<Bar>& input, bool streamed) : rows(input), live(streamed) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("0930-1600");
    }
    // Live, Tuesday and Wednesday come row by row. In between the caller says that nothing traded
    // up to Wednesday's opening (docs/pages/streaming.md).
    bool play() {
        if (!live) {
            run(rows.data(), static_cast<int>(rows.size()), "15", "60");
            return true;
        }
        bool taken = stream_begin(rows.data(), static_cast<int>(monday_rows), "15", "60");
        for (auto i = monday_rows; taken && i < rows.size(); ++i) {
            if (i == monday_rows + tuesday_rows) taken = stream_advance_time(rows[i].timestamp);
            taken = taken && stream_push_bar(rows[i]);
        }
        return taken && stream_end(false);
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < count; ++i)
            register_security_eval(static_cast<int>(i), requests[i], input_tf_, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (complete) shown_[static_cast<std::size_t>(id)] = bar.close;
    }
    void on_source_bar(const Bar&) override {
        for (const auto end = chart_time_close();
             !live && fed_ < rows.size() && rows[fed_].timestamp < end; ++fed_)
            for (std::size_t i = 0; i < count; ++i) {
                auto& cursor = cursors_[i];
                if (!cursor) cursor.emplace(make_runtime_security_cursor(requests[i], false, false, false));
                cursor->feed({rows[fed_], fed_, fed_ + 1}, [&](const Bar& bar, bool complete) {
                    if (complete) shown_[count + i] = bar.close;
                }, [] {});
            }
        reads.push_back(shown_);
    }

private:
    std::uint64_t fed_ = 0;
    std::array<std::optional<source::PineRuntimeSecurityCursor>, count> cursors_;
    Read shown_{};
};

bool check(bool all_days, bool live) {
    const auto rows = rows_of_three_days();
    const std::string name = std::string(all_days ? "all trading days" : "the hours of one date")
        + (live ? ", live" : ", over history");
    Chart chart(rows, live);
    const bool listed = all_days
        ? chart.set_symbol_calendar({{monday + opens, monday + closes}, {monday + day + opens, monday + day + early},
                                     {monday + 2 * day + opens, monday + 2 * day + closes}})
        : chart.add_session_correction(20300108, "0930-1300");
    const bool played = listed && chart.play();
    if (!played || !chart.last_error().empty() || chart.reads.size() != 12) {
        std::cerr << "NOT COMPARED [" << name << "]: expected 12 chart bars without an error, got "
                  << chart.reads.size() << " and '" << chart.last_error() << "'\n";
        return false;
    }
    // Tuesday's chart bars of 11:30 and 12:30, and Wednesday's first one. At 12:30 the first two
    // requested bars of Tuesday are over, those of 9:30 to 11:30 and of 11:30 to 13:00, and so is
    // the one of 9:30 to 13:00. Before that the longer ones show Monday.
    const double want[3][count]{{34, 26, 26}, {39, 39, 39}, {39, 39, 39}};
    bool ok = true;
    for (std::size_t bar = 0; bar < 3; ++bar)
        for (std::size_t i = 0; i < (live ? count : 2 * count); ++i) {
            const double got = chart.reads[9 + bar][i], expected = want[bar][i % count];
            if (got == expected) continue;
            std::cerr << "FAIL [" << name << "]: " << requests[i % count] << (i < count ? "" : ", made by the script")
                      << ", chart bar " << 9 + bar << ": expected the last trade " << expected << ", got " << got
                      << '\n';
            ok = false;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    for (const bool all_days : {true, false})
        for (const bool live : {false, true}) ok &= check(all_days, live);
    return ok ? 0 : 1;
}
