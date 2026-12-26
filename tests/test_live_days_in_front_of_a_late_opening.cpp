#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

// A date can have hours of its own that open long behind the usual opening, as where the market trades in the evening
// alone. In front of it a live run of daily bars has nothing more to wait for: the date's bar comes when these hours
// open, and no bar comes at the usual opening before. So a requested pair of days, a week or a month that ends with
// the day in front is over with that day's bar, live as over history. The dates and the prices are made up.
//
// Source of the expected values: the run over history over the same rows, and the count of the dates from 1 January on.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000, whole_day = 1440 * minute;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2035, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7); }  // Monday is 0

struct Row {
    const char* request;
    Stamp date;  // it trades from 18:00 to 19:00 alone
    const char* corrected;
    int last;  // the row of the day in front, with which the requested bar is over
};
// From Monday, 1 January, on each weekday has a row, and its number is its price.
const std::vector<Row> rows{
    {"2D", on(1, 19), "20350119", 14},  // the pairs count from the first of January, and this Friday is the 15th date
    {"W", on(1, 22), "20350122", 15},   // a Monday
    {"M", on(2, 1), "20350201", 23},    // the first date of a month
};

class Script final : public source::PineStrategyHost {
public:
    std::vector<std::pair<Stamp, int>> shown;  // on each chart bar the last row of the last whole requested bar

    explicit Script(const Row& row) : request_(row.request) {
        set_syminfo_type("stock");
        set_syminfo_timezone("UTC");
        set_syminfo_session("0915-1530:23456");
        told = add_session_correction(std::stoi(row.corrected), "1800-1900");
    }
    bool told = false;

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, request_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) whole_ = static_cast<int>(bar.close);
    }
    void on_source_bar(const Bar& bar) override { shown.emplace_back(bar.timestamp, whole_); }

    std::string request_;
    int whole_ = 0;
};

bool check(const Row& row) {
    std::vector<Bar> days;
    for (Stamp date = on(1, 1); date <= on(2, 9); ++date) {
        if (weekday(date) > 4) continue;
        const auto number = static_cast<double>(days.size() + 1);
        const int opens = date == row.date ? 1080 : 555;
        days.push_back({number, number, number, number, 1, date * whole_day + opens * minute});
    }
    const auto known = static_cast<std::size_t>(row.last - 3);
    Script whole(row), live(row);
    const auto fail = [&](const std::string& what) {
        std::cerr << "FAIL [" << row.request << " in front of " << row.corrected << "] " << what << '\n';
        return false;
    };
    if (!whole.told || !live.told) return fail("the hours were refused");
    whole.run(days.data(), static_cast<int>(days.size()), "D", "D");
    bool goes = live.stream_begin(days.data(), static_cast<int>(known), "D", "D");
    for (auto next = known; goes && next < days.size(); ++next) goes = live.stream_push_bar(days[next]);
    if (!goes || !whole.last_error().empty()) return fail("stopped: " + live.last_error() + whole.last_error());
    const auto in_front = static_cast<std::size_t>(row.last - 1);
    for (const auto& [name, run] : {std::pair("over history", &whole), std::pair("live", &live)}) {
        const auto& shown = run->shown;
        if (shown.size() == days.size() && shown[in_front].second == row.last) continue;
        return fail(std::string(name) + " the bar of row " + std::to_string(row.last) + " shows the request up to row "
                    + (shown.size() > in_front ? std::to_string(shown[in_front].second) : "none")
                    + ", expected its own");
    }
    return live.shown == whole.shown || fail("live another chart bar shows another requested bar than over history");
}
}  // namespace

int main() {
    bool ok = true;
    for (const Row& row : rows) ok &= check(row);
    return ok ? 0 : 1;
}
