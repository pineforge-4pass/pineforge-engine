#include <pineforge/na.hpp>
#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace {
using namespace pineforge;
constexpr std::int64_t minute = 60000, hour = 60 * minute, day = 24 * hour;
constexpr auto monday = (4 + 17 * 7) * day;

Bar candle(std::int64_t open, double close) {
    return {close, close, close, close, 1, open};
}

struct CloseReader final : source::PineStrategyHost {
    CloseReader(const char* tf, bool lookahead) : requested(tf), ahead(lookahead) {
        attach_pine_execution_adapter();
        configure_pine_strategy(source::PineStrategyConfig{});
        set_syminfo_string("tickerid", "FABLE:PEBBLE");
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, requested, input_tf_, ahead, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        close = bar.close;
        if (complete && first_requested < 0) first_requested = bar.timestamp;
    }
    void on_source_bar(const Bar& bar) override {
        opens.push_back(bar.timestamp);
        reads.push_back(close);
        if (opens.size() == 1 && !security_eval_states_.empty())
            native = security_eval_states_.front().native_feed_index >= 0;
    }

    std::string requested;
    bool ahead, native = false;
    double close = na<double>();
    std::int64_t first_requested = -1;
    std::vector<std::int64_t> opens;
    std::vector<double> reads;
};

bool aligned(const char* row, const CloseReader& host, const std::vector<Bar>& chart) {
    if (!host.last_error().empty() || host.opens.size() != chart.size()) {
        std::fprintf(stderr, "NOT COMPARED %s: expected %zu chart bars and no error; got %zu, '%s'\n",
                     row, chart.size(), host.opens.size(), host.last_error().c_str());
        return false;
    }
    for (std::size_t i = 0; i < chart.size(); ++i) {
        if (host.opens[i] != chart[i].timestamp) {
            std::fprintf(stderr, "NOT COMPARED %s: chart bar %zu expected %lld, got %lld\n", row, i,
                         static_cast<long long>(chart[i].timestamp), static_cast<long long>(host.opens[i]));
            return false;
        }
    }
    return true;
}

bool auxiliary(const char* row, CloseReader& host, const std::vector<Bar>& finer) {
    if (host.set_aux_security_feed(finer.data(), static_cast<int>(finer.size()), "60")) return true;
    std::fprintf(stderr, "NOT COMPARED %s: expected accepted finer bars, got '%s'\n",
                 row, host.last_error().c_str());
    return false;
}

bool first_hour(const char* row, bool split) {
    const auto open = split ? monday + 7 * hour : monday;
    CloseReader host("60", false);
    if (split) host.set_syminfo_session("0700-0700");
    std::vector<Bar> chart{candle(open, 41), candle(open + day, 53)};
    std::vector<Bar> finer;
    for (auto t = monday - hour; t < open + 2 * day; t += hour)
        finer.push_back(candle(t, 31 + (t - open) / hour));
    if (split) {
        host.set_syminfo_metadata("security_range_start_na_warmup", open - hour);
        if (!auxiliary(row, host, finer)) return false;
        host.run(chart.data(), static_cast<int>(chart.size()), "1D", "1D");
    } else {
        host.set_syminfo_metadata("series_origin_ms", open);
        host.run(finer.data(), static_cast<int>(finer.size()), "60", "1D");
    }
    if (!aligned(row, host, chart)) return false;
    // A stated 06:00 start includes the whole UTC date, starting at midnight.
    const auto want = monday;
    if (host.first_requested == want) return true;
    std::fprintf(stderr, "FAIL %s: first hour expected %lld, got %lld\n", row,
                 static_cast<long long>(want), static_cast<long long>(host.first_requested));
    return false;
}

bool chart_candle(const char* tf) {
    CloseReader host(tf, false);
    std::vector<Bar> chart, finer;
    for (int i = 0; i < 3; ++i) {
        chart.push_back(candle(monday + i * day, 47 + 13 * i));
        if (i != 1)
            for (int j = 0; j < 24; ++j)
                finer.push_back(candle(chart.back().timestamp + j * hour, 22 + j));
    }
    if (!auxiliary(tf, host, finer)) return false;
    host.run(chart.data(), static_cast<int>(chart.size()), tf, tf);
    if (!aligned(tf, host, chart)) return false;
    for (std::size_t i = 0; i < chart.size(); ++i) {
        if (host.reads[i] != chart[i].close) {
            std::fprintf(stderr, "FAIL %s: chart bar %zu expected own close %g, got %g\n",
                         tf, i, chart[i].close, host.reads[i]);
            return false;
        }
    }
    return true;
}

bool final_close(const char* chart_tf, const char* request_tf, std::int64_t width, int children) {
    CloseReader host(request_tf, true);
    std::vector<Bar> chart, native;
    for (int group = 0; group < 2; ++group) {
        const auto open = monday + group * children * width;
        for (int j = 0; j < children; ++j)
            chart.push_back(candle(open + j * width, 37 + 17 * group + j));
        native.push_back(candle(open, chart.back().close + 23));
    }
    if (!host.set_native_security_feed(request_tf, native.data(), static_cast<int>(native.size()))) {
        std::fprintf(stderr, "NOT COMPARED %s: expected accepted native bars, got '%s'\n",
                     request_tf, host.last_error().c_str());
        return false;
    }
    host.run(chart.data(), static_cast<int>(chart.size()), chart_tf, chart_tf);
    if (!aligned(request_tf, host, chart)) return false;
    if (!host.native) {
        std::fprintf(stderr, "NOT COMPARED %s: expected a native request site, got an unbacked site\n",
                     request_tf);
        return false;
    }
    for (std::size_t i = 0; i < chart.size(); ++i) {
        const auto want = native[i / children].close;
        if (host.reads[i] != want) {
            std::fprintf(stderr, "FAIL %s: chart bar %zu expected period close %g, got %g\n",
                         request_tf, i, want, host.reads[i]);
            return false;
        }
    }
    return true;
}
}  // namespace

int main() {
    const bool hours = first_hour("primary hours", false);
    const bool slice = first_hour("first auxiliary slice", true);
    const bool daily = chart_candle("1D");
    const bool fixed = chart_candle("1440");
    const bool week = final_close("1D", "W", day, 7);
    const bool intraday = final_close("15", "60", 15 * minute, 4);
    return hours && slice && daily && fixed && week && intraday ? 0 : 1;
}
