// A newly listed symbol gets its own first prices but the calendar's open.
// Lookahead shows that bar from the open; otherwise it appears at the end.
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/timeframe.hpp>

#include <array>
#include <cstdint>
#include <iostream>
#include <optional>
#include <vector>

namespace {
using pineforge::Bar;
using Millis = std::int64_t;
constexpr Millis hour = 3'600'000, day = 24 * hour;
constexpr Millis month = 90 * day;  // The month starts on Wednesday and lasts 30 days.
constexpr Millis listing_day = month + 21 * day;
constexpr Millis listing = listing_day + 13 * hour;
constexpr char symbol[] = "TEST:LATE";

struct Value {
    Bar bar;
    int index;
};
using Reading = std::optional<Value>;

class Host final : public pineforge::source::PineStrategyHost {
public:
    explicit Host(const char* tf) : target(tf) {}
    void configure_security_evaluators() override {
        register_security_eval(0, symbol, target, input_tf_, false, false, false);
        register_security_eval(1, symbol, target, input_tf_, true, false, false);
    }
    void evaluate_security(int id, const Bar& bar, bool) override {
        current.at(id) = Value{bar, pine_bar_index()};
    }
    void clear_security(int id) override { current.at(id).reset(); }
    void on_source_bar(const Bar& bar) override { chart.push_back({bar.timestamp, current}); }

    struct Tick {
        Millis time;
        std::array<Reading, 2> values;
    };
    std::vector<Tick> chart;

private:
    const char* target;
    std::array<Reading, 2> current;
};

std::ostream& operator<<(std::ostream& out, const Reading& value) {
    if (!value) return out << "na";
    const auto& b = value->bar;
    return out << "time=" << b.timestamp << " bar_index=" << value->index
               << " OHLC=" << b.open << ',' << b.high << ',' << b.low << ',' << b.close;
}

bool matches(const Reading& got, const Reading& want) {
    if (!got || !want) return !got && !want;
    const auto& a = got->bar;
    const auto& b = want->bar;
    return got->index == want->index && a.timestamp == b.timestamp
        && a.open == b.open && a.high == b.high && a.low == b.low && a.close == b.close;
}

Bar own_hour(Millis time) {
    const double price = 100 + (time - listing) / hour;
    return {price, time == listing + hour ? 400.0 : price + 10, price - 10, price + 1, 1, time};
}

bool check(const char* tf, Millis start, Millis end, double last) {
    // A symbol feed takes bars at the requested resolution. Build its first
    // bar from the symbol's hours, including the stamp supplied by aggregation.
    // A script's series dates each week and month by the day on which it opens.
    pineforge::TimeframeAggregator aggregate(tf, "60", "UTC", "24x7");
    pineforge::NativeCloseConfirmation dated;
    dated.dated_by_first_bar = false;
    std::optional<Bar> first;
    Millis completed = 0;
    for (auto t = listing; t < end; t += hour) {
        const auto result = aggregate.feed(own_hour(t), std::nullopt, std::nullopt, dated);
        if (!result.is_complete) continue;
        first = result.bar;
        completed = t + hour;
        break;
    }
    if (!first) {
        std::cerr << tf << " NOT COMPARED: expected first completion at " << end
                  << ", got no completed bar\n";
        return false;
    }
    if (completed != end) {
        std::cerr << tf << " NOT COMPARED: expected first completion at " << end
                  << ", got " << completed << '\n';
        return false;
    }
    std::vector<Bar> chart;
    for (auto t = month - 7 * day; t < end; t += hour)
        chart.push_back({500, 600, 10, 550, 1, t});
    Host host(tf);
    host.set_syminfo_timezone("UTC");
    host.set_syminfo_session("24x7");
    if (!host.set_syminfo_string("tickerid", "TEST:CHART")
        || !host.set_symbol_feed(symbol, tf, &*first, &completed, 1)) {
        std::cerr << tf << " NOT COMPARED: expected chart and feed installed, got error '"
                  << host.last_error() << "'\n";
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), "60", "60");
    if (host.last_run_status() != 0 || !host.last_error().empty()
        || host.chart.size() != chart.size()) {
        std::cerr << tf << " NOT COMPARED: expected status 0, no error, " << chart.size()
                  << " chart bars; got " << host.last_run_status() << ", '" << host.last_error()
                  << "', " << host.chart.size() << " bars\n";
        return false;
    }

    // First open = 100 + 0; high = max(400, last - 1 + 10) = 400;
    // low = 100 - 10 = 90; no earlier symbol bars means index 0.
    const Value expected{{100, 400, 90, last, 0, start}, 0};
    std::array<bool, 2> ok{true, true};
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto& tick = host.chart[i];
        if (tick.time != chart[i].timestamp) {
            std::cerr << tf << " NOT COMPARED: chart bar " << i << " expected time "
                      << chart[i].timestamp << ", got " << tick.time << '\n';
            return false;
        }
        for (int ahead : {0, 1}) {
            const Millis visible = ahead ? start : end - hour;
            const Reading want = tick.time < visible ? Reading{} : Reading{expected};
            const auto& got = tick.values[ahead];
            if (ok[ahead] && !matches(got, want)) {
                std::cerr << tf << " lookahead " << (ahead ? "on" : "off")
                          << " FAIL at " << tick.time << ": expected " << want
                          << ", got " << got << '\n';
                ok[ahead] = false;
            }
        }
    }
    return ok[0] && ok[1];
}

}  // namespace

int main() {
    // Each hour adds one to the price. The listing is two days after Monday.
    bool ok = check("240", listing_day + 12 * hour, listing_day + 16 * hour,
                    103);  // floor(13/4)*4 = 12; 100 + (16 - 13)
    ok &= check("1D", listing_day, listing_day + day, 111);  // 100 + (24 - 13)
    ok &= check("1W", listing_day - 2 * day, listing_day + 5 * day,
                207);  // 100 + (5*24 - 13)
    ok &= check("1M", month, month + 30 * day, 303);  // 100 + ((30 - 21)*24 - 13)
    return ok ? 0 : 1;
}
