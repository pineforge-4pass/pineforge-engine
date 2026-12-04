/*
 * test_security_daily_mark_independence.cpp -- #1107 part (b), rule R2.
 *
 * R2: an explicitly lookahead-on "D" site gives the same high and low whether
 * or not another site of the script carries the opt-in mark. The default
 * projection is decided per site, so one site's mark never changes another
 * site's values.
 *
 * The script under test holds the five daily requests of the chart's symbol,
 *
 *     request.security(syminfo.tickerid, "D", <field>, lookahead = barmerge.lookahead_on)
 *
 * with <field> = time, open, high, low and close. The code generator registers
 * the bare close through the chart-evaluation overload, which carries the
 * mark, and the other four through the plain overload. No native "D" feed is
 * installed: with one, the default is off for every "D" site under either rule
 * and the rows could not tell the rules apart.
 *
 * G rows run the script as generated (the close site marked). K rows run it
 * with no site marked. On every chart bar of a day, R2 expects the high site
 * to read that whole day's high and the low site that whole day's low. Each
 * day's high and low sit on a later bar than the day's first, so a developing
 * value differs from the whole-day value on the bars before them.
 *
 * The close site is the marked one and keeps its own table, so it has no row.
 *
 * Output: for each row its OBSERVED and EXPECTED lines, then a PASS or FAIL
 * line. Exit status 1 when a row failed.
 */

#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

using namespace pineforge;

namespace {

constexpr std::int64_t kOriginMs = 1'704'067'200'000LL;  // 2024-01-01T00:00:00Z
constexpr std::int64_t kDayMs = 86'400'000LL;

int rows_failed = 0;

enum class Field { time, open, high, low, close };

// One invented chart bar.
struct Quote {
    double open;
    double high;
    double low;
    double close;
};

struct Shape {
    const char* chart_tf;       // the chart's timeframe, in minutes
    int bars_per_day;
    std::vector<Field> order;   // the order the five requests are registered in
    std::vector<Quote> quotes;  // whole days of bars_per_day bars each
};

// Three days of four six-hour bars. The day highs are on bars 3, 4 and 2 of
// their day; the day lows are on bars 4, 2 and 3.
Shape four_bar_days() {
    return {"360", 4,
            {Field::time, Field::open, Field::high, Field::low, Field::close},
            {
                // day 1: high 112 (bar 3), low 91 (bar 4)
                {100.0, 103.0, 98.0, 101.0},
                {101.0, 104.0, 97.0, 102.0},
                {102.0, 112.0, 99.0, 110.0},
                {110.0, 111.0, 91.0, 95.0},
                // day 2: high 120 (bar 4), low 85 (bar 2)
                {95.0, 96.0, 93.0, 94.0},
                {94.0, 97.0, 85.0, 90.0},
                {90.0, 99.0, 88.0, 98.0},
                {98.0, 120.0, 96.0, 118.0},
                // day 3: high 131 (bar 2), low 109 (bar 3)
                {118.0, 119.0, 116.0, 117.0},
                {117.0, 131.0, 115.0, 130.0},
                {130.0, 130.0, 109.0, 112.0},
                {112.0, 114.0, 110.0, 113.0},
            }};
}

// The variant: two days of six four-hour bars, with the close request first.
// The day highs are on bars 6 and 4 of their day; the day lows are on bars 5
// and 6.
Shape six_bar_days() {
    return {"240", 6,
            {Field::close, Field::low, Field::high, Field::open, Field::time},
            {
                // day 1: high 66 (bar 6), low 41 (bar 5)
                {50.0, 52.0, 49.0, 51.0},
                {51.0, 53.0, 50.0, 52.0},
                {52.0, 54.0, 48.0, 49.0},
                {49.0, 51.0, 47.0, 50.0},
                {50.0, 55.0, 41.0, 44.0},
                {44.0, 66.0, 43.0, 65.0},
                // day 2: high 79 (bar 4), low 57 (bar 6)
                {65.0, 67.0, 64.0, 66.0},
                {66.0, 68.0, 63.0, 64.0},
                {64.0, 65.0, 62.0, 63.0},
                {63.0, 79.0, 61.0, 78.0},
                {78.0, 78.0, 70.0, 71.0},
                {71.0, 72.0, 57.0, 58.0},
            }};
}

// The script's five requests, registered as the code generator emits them.
class DailyScript final : public source::PineStrategyHost {
public:
    DailyScript(std::vector<Field> order, bool mark_close)
        : order_(std::move(order)), mark_close_(mark_close),
          latest_(order_.size(), na<double>()), reads_(order_.size()) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        for (std::size_t index = 0; index < order_.size(); ++index) {
            const int id = static_cast<int>(index);
            if (mark_close_ && order_[index] == Field::close) {
                // The bare close: the chart-evaluation overload, which carries the mark.
                register_security_chart_eval(id, "D", input_tf_, true, false, false);
            } else {
                // time, open, high and low: the plain overload, with no mark.
                register_security_eval(id, "D", input_tf_, true, false);
            }
        }
    }

    void evaluate_security(int id, const Bar& bar, bool) override {
        const std::size_t index = static_cast<std::size_t>(id);
        if (id < 0 || index >= order_.size()) return;
        switch (order_[index]) {
        case Field::time: latest_[index] = static_cast<double>(bar.timestamp); break;
        case Field::open: latest_[index] = bar.open; break;
        case Field::high: latest_[index] = bar.high; break;
        case Field::low: latest_[index] = bar.low; break;
        case Field::close: latest_[index] = bar.close; break;
        }
    }

    void clear_security(int id) override {
        const std::size_t index = static_cast<std::size_t>(id);
        if (id >= 0 && index < latest_.size()) latest_[index] = na<double>();
    }

    void on_source_bar(const Bar&) override {
        for (std::size_t index = 0; index < order_.size(); ++index)
            reads_[index].push_back(latest_[index]);
    }

    // What every chart bar read from the request of one field.
    std::vector<double> chart_reads(Field field) const {
        for (std::size_t index = 0; index < order_.size(); ++index)
            if (order_[index] == field) return reads_[index];
        return {};
    }

private:
    std::vector<Field> order_;
    bool mark_close_;
    std::vector<double> latest_;
    std::vector<std::vector<double>> reads_;
};

struct Reads {
    std::string error;
    std::vector<double> high;
    std::vector<double> low;
};

Reads run_script(const Shape& shape, bool mark_close) {
    std::vector<Bar> bars;
    const std::int64_t step = kDayMs / shape.bars_per_day;
    for (std::size_t index = 0; index < shape.quotes.size(); ++index) {
        const Quote& quote = shape.quotes[index];
        bars.push_back(Bar{quote.open, quote.high, quote.low, quote.close, 1.0,
                           kOriginMs + static_cast<std::int64_t>(index) * step});
    }
    DailyScript script(shape.order, mark_close);
    script.run(bars.data(), static_cast<int>(bars.size()), shape.chart_tf, shape.chart_tf);
    return {script.last_error(), script.chart_reads(Field::high),
            script.chart_reads(Field::low)};
}

// R2's value on every chart bar: the high (or the low) of that bar's whole day,
// taken from the invented bars and from no run.
std::vector<double> whole_day(const Shape& shape, bool want_high) {
    std::vector<double> out;
    const std::size_t per_day = static_cast<std::size_t>(shape.bars_per_day);
    for (std::size_t index = 0; index < shape.quotes.size(); ++index) {
        const std::size_t first = index - index % per_day;
        double value = want_high ? shape.quotes[first].high : shape.quotes[first].low;
        for (std::size_t other = first + 1;
             other < first + per_day && other < shape.quotes.size(); ++other) {
            value = want_high ? std::max(value, shape.quotes[other].high)
                              : std::min(value, shape.quotes[other].low);
        }
        out.push_back(value);
    }
    return out;
}

bool same(double left, double right) {
    if (is_na(left) && is_na(right)) return true;
    if (is_na(left) || is_na(right)) return false;
    return left == right;
}

bool same_values(const std::vector<double>& left, const std::vector<double>& right) {
    if (left.size() != right.size()) return false;
    for (std::size_t index = 0; index < left.size(); ++index)
        if (!same(left[index], right[index])) return false;
    return true;
}

std::string text_of(const std::vector<double>& values) {
    std::string out = "[";
    for (std::size_t index = 0; index < values.size(); ++index) {
        char cell[48];
        if (is_na(values[index])) std::snprintf(cell, sizeof cell, "na");
        else std::snprintf(cell, sizeof cell, "%.2f", values[index]);
        if (index != 0) out += ",";
        out += cell;
    }
    return out + "]";
}

void finish(const char* row, const std::string& error, bool pass) {
    if (!error.empty()) std::printf("ROW %s NOT COMPARED: %s\n", row, error.c_str());
    const bool ok = pass && error.empty();
    std::printf("ROW %s %s\n", row, ok ? "PASS" : "FAIL");
    if (!ok) ++rows_failed;
}

// R2 on one field: with the close site marked, every chart bar reads its whole
// day's value, which is also what the same script reads with no site marked.
void check_marked(const char* row, const char* field, const std::string& error,
                  const std::vector<double>& marked, const std::vector<double>& unmarked,
                  const std::vector<double>& want) {
    std::printf("ROW %s OBSERVED close-marked %s=%s no-mark %s=%s\n", row, field,
                text_of(marked).c_str(), field, text_of(unmarked).c_str());
    std::printf("ROW %s EXPECTED close-marked %s=%s no-mark %s=%s\n", row, field,
                text_of(want).c_str(), field, text_of(want).c_str());
    finish(row, error, same_values(marked, want) && same_values(marked, unmarked));
}

void check_shape(const Shape& shape, const char* high_row, const char* low_row,
                 const char* control_row) {
    const std::vector<double> day_high = whole_day(shape, true);
    const std::vector<double> day_low = whole_day(shape, false);
    const Reads marked = run_script(shape, true);
    const Reads unmarked = run_script(shape, false);
    const std::string error = marked.error.empty() ? unmarked.error : marked.error;

    // R2 (high): the close site's mark does not change the high site. On every
    // chart bar, mid-day bars included, it reads the whole day's high.
    check_marked(high_row, "high", error, marked.high, unmarked.high, day_high);

    // R2 (low): the close site's mark does not change the low site. On every
    // chart bar, mid-day bars included, it reads the whole day's low.
    check_marked(low_row, "low", error, marked.low, unmarked.low, day_low);

    // Control for R2: with no site marked, the high and low sites read the
    // whole day's high and low. R2 leaves this run as it is.
    std::printf("ROW %s OBSERVED no-mark high=%s low=%s\n", control_row,
                text_of(unmarked.high).c_str(), text_of(unmarked.low).c_str());
    std::printf("ROW %s EXPECTED no-mark high=%s low=%s\n", control_row,
                text_of(day_high).c_str(), text_of(day_low).c_str());
    finish(control_row, unmarked.error,
           same_values(unmarked.high, day_high) && same_values(unmarked.low, day_low));
}

}  // namespace

int main() {
    check_shape(four_bar_days(), "G1.high.close-marked.reads-whole-day-high",
                "G2.low.close-marked.reads-whole-day-low",
                "K1.control.no-mark.reads-whole-day-high-and-low");
    // The variant rows: another bar count per day, other positions of the
    // day's high and low, and another registration order.
    check_shape(six_bar_days(), "G1v.high.close-marked.reads-whole-day-high",
                "G2v.low.close-marked.reads-whole-day-low",
                "K1v.control.no-mark.reads-whole-day-high-and-low");
    std::printf("SUMMARY failed=%d\n", rows_failed);
    return rows_failed == 0 ? 0 : 1;
}
