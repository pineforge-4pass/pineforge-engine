#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

// A market can trade on a date that its hours leave out, and the date is "a day like the others"
// then (docs/pages/mtf.md). A chart of hours is joined from rows of 15 minutes here, and the last
// row of each hour is missing. A requested bar that reaches its end with the chart bar is over with
// it all the same, on the Saturday as on the other days: a value and an array, written in the script
// or made while it runs. The dates, the hours and the prices are made up.

namespace {
using namespace pineforge;
using Array = std::vector<double>;

constexpr std::int64_t minute = 60'000;
constexpr int dates[]{5, 6, 7, 9};  // January 2034, from Thursday to Monday
constexpr int opens = 9, closes = 15;

// The time of a row is its price, too: 7 January, 10:30 reads 71030.
constexpr double price(int date, int hour, int at) { return date * 10000 + hour * 100 + at; }

constexpr const char* timeframes[]{"30", "60", "120", "30"};
constexpr const char* names[]{"\"30\"", "\"60\"", "\"120\"", "an array of \"30\""};
constexpr std::size_t requests = std::size(timeframes), array = requests - 1;

struct Reader final : source::PineStrategyHost {
    // By chart bar what each request holds: the written ones, then the same ones made in the run.
    std::vector<std::array<Array, 2 * requests>> bars;

    Reader() { runtime_contexts().enable_history(); }

private:
    std::array<Array, 2 * requests> now_;
    std::vector<source::PineRuntimeSecurityCursor> made_;
    std::uint64_t fed_ = 0;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t i = 0; i < array; ++i)
            register_security_eval(static_cast<int>(i), timeframes[i], input_tf_, false, false);
        register_security_lower_tf_eval(static_cast<int>(array), timeframes[array], input_tf_);
    }
    void clear_security(int id) override {
        if (static_cast<std::size_t>(id) == array) now_[array].clear();
    }
    void evaluate_security(int id, const Bar& bar, bool complete) override {
        if (!complete) return;
        auto& now = now_[static_cast<std::size_t>(id)];
        if (static_cast<std::size_t>(id) != array || security_lower_tf_sub_bar_index(id) == 0) now.clear();
        now.push_back(bar.close);
    }
    void on_source_bar(const Bar&) override {
        if (made_.empty())
            for (std::size_t i = 0; i < requests; ++i)
                made_.push_back(make_runtime_security_cursor(timeframes[i], false, false, i == array));
        // As in a compiled script, its own requests take the rows up to the chart bar's end.
        for (const auto end = runtime_security_frontier(); fed_ < end; ++fed_)
            for (std::size_t i = 0; i < requests; ++i) {
                auto& now = now_[requests + i];
                made_[i].feed({runtime_contexts().row(fed_).value(), fed_, fed_ + 1},
                              [&](const Bar& bar, bool complete) {
                                  if (!complete) return;
                                  if (i != array) now.clear();
                                  now.push_back(bar.close);
                              },
                              [&] { if (i == array) now.clear(); });
            }
        bars.push_back(now_);
    }
};

std::ostream& operator<<(std::ostream& out, const Array& list) {
    out << '{';
    for (const double value : list) out << ' ' << value;
    return out << " }";
}

bool check(const char* hours) {
    std::vector<Bar> rows;
    std::vector<std::array<Array, requests>> expected;
    std::vector<std::string> times;
    Array two_hours;  // from 9, 11 or 13 o'clock on: over with the second one
    for (const int date : dates)
        for (int hour = opens; hour < closes; ++hour) {
            for (const int at : {0, 15, 30}) {
                const double paid = price(date, hour, at);
                rows.push_back({paid, paid, paid, paid, 1,
                    ((native_calendar::native_civil_days(2034, 1, date) * 24 + hour) * 60 + at) * minute});
            }
            const double half = price(date, hour, 15), whole = price(date, hour, 30);
            if ((hour - opens) % 2) two_hours = {whole};
            expected.push_back({{Array{whole}, Array{whole}, two_hours, Array{half, whole}}});
            times.push_back("January " + std::to_string(date) + ", " + std::to_string(hour) + ":00");
        }
    // No row tells that the last chart bar is over. The run doesn't play it.
    expected.pop_back();

    Reader reader;
    reader.set_syminfo_timezone("UTC");
    reader.set_syminfo_session(hours);
    reader.run(rows.data(), static_cast<int>(rows.size()), "15", "60");
    const auto played = reader.bars.size();
    if (reader.last_run_status() != 0 || !reader.last_error().empty() || played != expected.size()) {
        std::cerr << "NOT COMPARED " << hours << ": expected " << expected.size()
                  << " chart bars without an error, got " << played << ", '" << reader.last_error() << "'\n";
        return false;
    }
    bool ok = true;
    for (std::size_t request = 0; request < 2 * requests; ++request)
        for (std::size_t bar = 0; bar < expected.size(); ++bar) {
            const auto &want = expected[bar][request % requests], &got = reader.bars[bar][request];
            if (got == want) continue;
            std::cerr << "FAIL " << hours << ", " << names[request % requests]
                      << (request < requests ? "" : ", made during the run") << ", on " << times[bar] << ": expected "
                      << want << ", got " << got << '\n';
            ok = false;
            break;
        }
    return ok;
}
}  // namespace

int main() {
    bool ok = true;
    // With named days, and with a night in front of the day.
    for (const char* hours : {"0900-1500:23456", "1700-0100,0900-1500"}) ok &= check(hours);
    return ok ? 0 : 1;
}
