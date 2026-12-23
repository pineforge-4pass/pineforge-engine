#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <array>
#include <cstdint>
#include <iostream>
#include <optional>
#include <string>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t hour = 3'600'000;
constexpr std::int64_t monday = 1'704'067'200'000;
constexpr double other = 10'000;
constexpr double settlement = 1'000;

struct Values {
    double close = na<double>();
    double previous = na<double>();
    double open = na<double>();
};

struct Expression {
    Values visible;
    double last = na<double>();
    int completed = 0;

    void evaluate(const Bar& bar, bool complete) {
        visible = {bar.close, last, bar.open};
        if (complete) {
            last = bar.close;
            ++completed;
        }
    }
};

struct Read {
    std::int64_t stamp;
    std::array<Expression, 4> sites;
};

class Host final : public source::PineStrategyHost {
public:
    Host(const std::string& request, bool ahead) : tf(request), lookahead(ahead) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
    }

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, tf, input_tf_, lookahead);
        register_security_eval(1, tf, input_tf_, lookahead, false);
        register_security_eval(2, "TEST:OTHER", tf, input_tf_, lookahead, false, false);
    }

    void evaluate_security(int id, const Bar& bar, bool complete) override {
        sites.at(id).evaluate(bar, complete);
    }

    void clear_security(int id) override { sites.at(id).visible = {}; }

    void on_source_bar(const Bar& bar) override {
        if (!cursor) cursor.emplace(make_runtime_security_cursor(tf, lookahead, false, false, false));
        const auto index = static_cast<std::uint64_t>(reads.size());
        cursor->feed({bar, index, index + 1}, [&](const Bar& requested, bool complete) {
            source::PineRuntimeSecurityScope scope(*this, *cursor);
            sites[3].evaluate(requested, complete);
        }, [] {});
        reads.push_back({bar.timestamp, sites});
    }

    std::vector<Read> reads;

private:
    std::string tf;
    bool lookahead;
    std::optional<source::PineRuntimeSecurityCursor> cursor;
    std::array<Expression, 4> sites{};
};

bool matches(double got, double want) {
    return got == want || (is_na(got) && is_na(want));
}

bool check(const std::string& chart, int bars_per_day, int days_per_week,
           const std::string& tf, int days_per_request, bool ahead, bool native = false,
           const std::string& input = "") {
    const auto label = chart + "->" + tf + (ahead ? " on" : " off")
        + (native ? " native" : "") + " days=" + std::to_string(days_per_week)
        + (input.empty() ? "" : " input=" + input);
    const int width = days_per_request * bars_per_day;
    const int count = 6 * days_per_week * bars_per_day;
    const bool weekdays = days_per_week == 5;
    const int start = weekdays ? 9 : 0;
    const int step = (weekdays ? 8 : 24) / bars_per_day;
    std::vector<Bar> bars, foreign, official;
    std::vector<std::int64_t> ends;
    for (int i = 0; i < count; ++i) {
        const int day = i / bars_per_day;
        const int date = day / days_per_week * 7 + day % days_per_week;
        const auto stamp = monday + (24 * date + start + i % bars_per_day * step) * hour;
        const double price = 100 + 2 * i;
        bars.push_back({price, price + 2, price - 1, price + 1, 1, stamp});
        if ((i + 1) % width == 0) {
            const auto& first = bars[i + 1 - width];
            foreign.push_back({first.open + other, price + 2 + other, first.low + other,
                               price + 1 + other, 1, first.timestamp});
            if (native)
                official.push_back({first.open + settlement, price + 2 + settlement,
                                    first.low + settlement, price + 1 + settlement, 1, first.timestamp});
            ends.push_back(stamp + step * hour);
        }
    }

    Host host(tf, ahead);
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session(weekdays ? "0900-1700:23456" : "24x7");
    if (native && !host.set_native_security_feed(tf, official.data(),
                                                 static_cast<int>(official.size()))) {
        std::cerr << label << " NOT COMPARED: expected installed native feed, got "
                  << host.last_error() << '\n';
        return false;
    }
    if (!host.set_symbol_feed("TEST:OTHER", tf, foreign.data(), ends.data(),
                              static_cast<int>(foreign.size()))) {
        std::cerr << label << " NOT COMPARED: expected installed symbol feed, got "
                  << host.last_error() << '\n';
        return false;
    }
    host.run(bars.data(), count, input.empty() ? chart : input, chart);
    if (!host.last_error().empty() || host.reads.size() != bars.size()) {
        std::cerr << label << " NOT COMPARED: expected " << count << " chart reads without error, got "
                  << host.reads.size() << " error=" << host.last_error() << '\n';
        return false;
    }
    constexpr const char* names[] = {"omitted gaps", "gaps off", "symbol", "series"};
    for (int i = 0; i < count; ++i) {
        const auto& read = host.reads[i];
        if (read.stamp != bars[i].timestamp) {
            std::cerr << label << " NOT COMPARED: bar " << i << " expected stamp "
                      << bars[i].timestamp << ", got " << read.stamp << '\n';
            return false;
        }
        // Historical lookahead on delivers on the first chart bar, off on the last.
        const int delivered = ahead ? i / width + 1 : (i + 1) / width;
        for (std::size_t site = 0; site < read.sites.size(); ++site) {
            const double shift = site == 2 ? other : native ? settlement : 0;
            Values want;
            if (delivered > 0) {
                want.open = bars[(delivered - 1) * width].open + shift;
                want.close = bars[delivered * width - 1].close + shift;
            }
            if (delivered > 1) want.previous = bars[(delivered - 1) * width - 1].close + shift;
            const auto& got = read.sites[site].visible;
            if (!matches(got.close, want.close) || !matches(got.previous, want.previous)
                || !matches(got.open, want.open) || read.sites[site].completed != delivered) {
                std::cerr << "FAIL " << label << ' ' << names[site] << " bar " << i
                          << " (close, close[1], open, completed) expected "
                          << want.close << ", " << want.previous << ", " << want.open << ", "
                          << delivered << " got " << got.close << ", " << got.previous
                          << ", " << got.open << ", " << read.sites[site].completed << '\n';
                return false;
            }
        }
    }
    return true;
}
} // namespace

int main() {
    bool ok = true;
    for (bool ahead : {true, false}) {
        for (int days : {7, 5}) {
            for (int children : {2, 1}) {
                const char* chart = children == 1 ? "D" : days == 7 ? "720" : "240";
                ok &= check(chart, children, days, "D", 1, ahead);
                ok &= check(chart, children, days, "W", days, ahead);
                ok &= check(chart, children, days, "2W", 2 * days, ahead);
                if (children > 1) ok &= check(chart, children, days, "D", 1, ahead, true);
            }
        }
        // The input can name the chart's timeframe in another word.
        ok &= check("D", 1, 7, "W", 7, ahead, false, "1D");
        ok &= check("1D", 1, 7, "W", 7, ahead, false, "D");
        ok &= check("720", 2, 7, "D", 1, ahead, false, "43200S");
    }
    return ok ? 0 : 1;
}
