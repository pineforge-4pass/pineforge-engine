#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

// A chart bar can hold several days. A request that the script makes while it runs begins with
// the chart bar and not with each day in it. So with lookahead it reads the week that holds the
// chart bar's opening, and with gaps it keeps a week that came on any of the days. The dates
// and prices are made up.

namespace {
using namespace pineforge;

constexpr double none = std::numeric_limits<double>::quiet_NaN();

struct Form {
    const char* name;
    bool ahead, gaps;
    std::vector<double> weeks;  // the close that each chart bar reads
};

class Chart final : public source::PineStrategyHost {
public:
    std::vector<double> reads;

    Chart(const std::vector<Bar>& days, const Form& form) : days_(days), form_(form) {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }

private:
    void on_source_bar(const Bar&) override {
        if (!week_) week_.emplace(make_runtime_security_cursor("1W", form_.ahead, form_.gaps, false));
        const auto end = chart_time_close();
        for (; next_ < days_.size() && days_[next_].timestamp < end; ++next_)
            week_->feed({days_[next_], next_, next_ + 1}, [&](const Bar& week, bool) { value_ = week.close; },
                        [&] { if (form_.gaps) value_ = none; });
        reads.push_back(value_);
    }

    const std::vector<Bar>& days_;
    const Form& form_;
    std::optional<source::PineRuntimeSecurityCursor> week_;
    std::size_t next_ = 0;
    double value_ = none;
};

std::string text(const std::vector<double>& values) {
    std::string out;
    for (const double value : values) out += std::isnan(value) ? " na" : ' ' + std::to_string(static_cast<int>(value));
    return out.empty() ? " nothing" : out;
}

// Over all days, or live behind the first chart bar.
bool check(const std::vector<Bar>& days, const Form& form, bool live) {
    Chart chart(days, form);
    if (live) {
        bool taken = chart.stream_begin(days.data(), 3, "1D", "3D");
        for (std::size_t i = 3; taken && i < days.size(); ++i) taken = chart.stream_push_bar(days[i]);
        if (taken) (void)chart.stream_end(false);
    } else {
        chart.run(days.data(), static_cast<int>(days.size()), "1D", "3D");
    }
    if (chart.last_error().empty() && text(chart.reads) == text(form.weeks)) return true;
    std::cerr << "FAIL weeks " << form.name << (live ? ", live" : ", over history") << ": expected"
              << text(form.weeks) << ", got" << text(chart.reads) << ", '" << chart.last_error() << "'\n";
    return false;
}
}  // namespace

int main() {
    // Day n of January 2024 closes at n. The 1st is a Monday, so weeks close at 7, 14 and 21.
    // The chart bars hold the days 1 to 3, 4 to 6, 7 to 9 and so on, up to 19 to 21.
    std::vector<Bar> days;
    for (int n = 1; n <= 21; ++n) {
        const double price = n;
        days.push_back({price, price, price, price, 1, native_calendar::native_civil_days(2024, 1, n) * 86'400'000});
    }
    const Form plain{"", false, false, {none, none, 7, 7, 14, 14, 21}};
    const Form gaps{"with gaps", false, true, {none, none, 7, none, 14, none, 21}};
    const Form ahead{"with lookahead", true, false, {7, 7, 7, 14, 14, 21, 21}};
    const Form both{"with lookahead and gaps", true, true, {7, none, none, 14, none, 21, none}};
    bool ok = true;
    for (const auto* form : {&plain, &gaps, &ahead, &both}) ok &= check(days, *form, false);
    // Live, a request with lookahead can't know the end of the week.
    for (const auto* form : {&plain, &gaps}) ok &= check(days, *form, true);
    return ok ? 0 : 1;
}
