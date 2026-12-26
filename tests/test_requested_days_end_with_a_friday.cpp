#include <pineforge/native_calendar.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstddef>
#include <cstdint>
#include <iostream>
#include <string>
#include <tuple>
#include <vector>

// With hours such as 0845-1345,1500-0500 a day ends with its day part, and Friday's evening is Monday's: "A part over
// midnight ends on its trading date, wherever it stands in the text" (docs/pages/native-engine.md, "Session strings").
// "With lookahead off, a chart bar sees the last period that has ended by the chart bar's end" (docs/pages/mtf.md). So
// a requested bar of two or three days that ends with a Friday is there on the last chart bar of that day part, before
// the evening: over history, live, and where the data end with it. For forex, cfd and crypto a requested bar waits
// for its close, and it "ends with the chart's bar that reaches the close" (docs/pages/native-engine.md, "Bars on the
// grid of a chart"). That is the same chart bar. A week ends there as well. The dates and the prices are made up.
//
// expectation corrected: such a bar is there on the last chart bar of the night behind that Friday, on a Saturday -> on
// that of Friday's day part, because of the first of these sentences.

namespace {
using namespace pineforge;
using Stamp = std::int64_t;

constexpr Stamp minute = 60'000;
constexpr Stamp on(int month, int day) { return native_calendar::native_civil_days(2030, month, day); }
constexpr int weekday(Stamp date) { return static_cast<int>((date + 3) % 7) + 1; }  // Monday is 1

// Monday, 4 February, is the 25th trading day of its year, and with it a bar of two days begins and one of three. In
// the live part a bar of three days ends with Friday, 22 February, and one of two days with Friday, 1 March. The data
// end with a Friday, too, and with a bar of both.
constexpr Stamp first = on(2, 4), live_from = on(2, 21), last = on(3, 15);

struct Request {
    const char* timeframe;
    int days;  // 0 stands for a week
};
constexpr Request requests[]{{"2D", 2}, {"3D", 3}, {"W", 0}};

class Script final : public source::PineStrategyHost {
public:
    std::vector<double> reads;  // by chart bar the close of the last whole requested one

    Script(const char* hours, const char* type, const char* request) : request_(request) {
        set_syminfo_type(type);
        set_syminfo_timezone("UTC");
        set_syminfo_session(hours);
    }

private:
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, request_, input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) shown_ = bar.close;
    }
    void on_source_bar(const Bar&) override { reads.push_back(shown_); }

    const std::string request_;
    double shown_ = 0;
};

// A time as the month, the date and the clock, such as 2-22/1330.
std::string when(Stamp time) {
    const auto date = native_calendar::native_civil_date(time / (1440 * minute));
    const auto of_day = time / minute % 1440;
    return std::to_string(date.month) + '-' + std::to_string(date.day) + '/'
        + std::to_string(10000 + of_day / 60 * 100 + of_day % 60).substr(1);
}

bool check(const char* hours, const char* type, const Request& request, bool live) {
    std::vector<Bar> rows;     // of 15 minutes, each with its number for a price
    std::vector<double> want;  // by row the close of the last whole requested bar
    std::size_t known = 0;
    double shown = 0;
    int number = 0;
    for (Stamp date = on(1, 1); date <= last; ++date) {
        if (weekday(date) > 5) continue;
        ++number;
        if (date < first) continue;
        if (date == live_from) known = rows.size();
        const Stamp evening = date - (weekday(date) == 1 ? 3 : 1);
        for (const auto& [opens_on, opens, closes] : {std::tuple(evening, 900, 1740), std::tuple(date, 525, 825)})
            for (int at = opens; at < closes; at += 15) {
                const auto price = static_cast<double>(rows.size() + 1);
                rows.push_back({price, price, price, price, 1, (opens_on * 1440 + at) * minute});
                want.push_back(shown);
            }
        if (request.days ? number % request.days == 0 : weekday(date) == 5) want.back() = shown = rows.back().close;
    }

    const auto name = std::string(hours) + ", " + type + ", a request for " + request.timeframe
        + (live ? ", live" : ", over history");
    Script script(hours, type, request.timeframe);
    bool taken = true;
    if (live) {
        taken = script.stream_begin(rows.data(), static_cast<int>(known), "15", "15");
        for (auto row = known; taken && row < rows.size(); ++row) taken = script.stream_push_bar(rows[row]);
        taken = taken && script.stream_end(false);
    } else {
        script.run(rows.data(), static_cast<int>(rows.size()), "15", "15");
        taken = !script.last_run_status();
    }
    if (!taken || !script.last_error().empty() || script.reads.size() != rows.size()) {
        std::cerr << "NOT COMPARED " << name << ": expected " << rows.size() << " bars without an error, got "
                  << script.reads.size() << " and '" << script.last_error() << "'\n";
        return false;
    }
    std::size_t wrong = 0, bar = 0;
    for (std::size_t row = 0; row < rows.size(); ++row)
        if (script.reads[row] != want[row] && !wrong++) bar = row;
    if (!wrong) return true;
    std::cerr << "FAIL " << name << ": " << wrong << " chart bars, the first is that of " << when(rows[bar].timestamp)
              << ": expected the close " << want[bar] << ", got " << script.reads[bar] << '\n';
    return false;
}
}  // namespace

int main() {
    bool ok = true;
    for (const char* hours : {"0845-1345,1500-0500", "0845-1345,1500-0500:23456", "0845-1345U1500-0500:23456"})
        for (const char* type : {"futures", "cfd"})
            for (const auto& request : requests)
                for (const bool live : {false, true}) ok &= check(hours, type, request, live);
    return ok ? 0 : 1;
}
