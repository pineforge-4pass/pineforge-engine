#include <pineforge/bar.hpp>
#include <pineforge/na.hpp>
#include <pineforge/series.hpp>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/ta.hpp>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <vector>

namespace {
using namespace pineforge;

constexpr std::int64_t kSlotMs = 15 * 60 * 1000;
constexpr std::int64_t kOpenMs = 9 * 60 * 60 * 1000;
constexpr std::int64_t at(int slot) { return kOpenMs + slot * kSlotMs; }
constexpr char kChartTf[] = "15";

Bar bar_at(int slot, double close) {
    return Bar{close, close + 1, close - 1, close, 1, at(slot)};
}

struct Value {
    double close, previous, sma;
};

struct Read {
    std::int64_t open;
    Value value;
};

struct Evaluation {
    std::size_t reads_before;
    std::int64_t label;
    bool complete;
};

class RequestHistory final : public source::PineStrategyHost {
public:
    explicit RequestHistory(bool adapter = false) {
        register_security_eval(0, "30", kChartTf, false, false);
        set_syminfo_timezone("UTC");
        set_syminfo_session("0900-1200");
        if (adapter) {
            set_syminfo_metadata("security_range_start_na_warmup", static_cast<double>(at(0)));
        }
    }

    void evaluate_security(int, const Bar& bar, bool complete) override {
        evaluations.push_back({reads.size(), bar.timestamp, complete});
        if (!complete) return;
        history_.push(bar.close);
        value_ = {bar.close, history_[1], sma_.compute(bar.close)};
    }

    void on_source_bar(const Bar& bar) override {
        reads.push_back({bar.timestamp, value_});
    }

    std::vector<Evaluation> evaluations;
    std::vector<Read> reads;

private:
    Series<double> history_{2};
    ta::SMA sma_{2};
    Value value_{na<double>(), na<double>(), na<double>()};
};

bool run(RequestHistory& host, const char* rows, std::initializer_list<Bar> bars) {
    host.run(bars.begin(), static_cast<int>(bars.size()), kChartTf, kChartTf);
    if (!host.last_error().empty() || host.reads.size() != bars.size()) {
        std::fprintf(stderr, "NOT COMPARED %s: run error '%s'; reads %zu, expected %zu\n",
                     rows, host.last_error().c_str(), host.reads.size(), bars.size());
        return false;
    }
    std::size_t i = 0;
    for (const auto& bar : bars) {
        const auto open = host.reads[i].open;
        if (open != bar.timestamp) {
            std::fprintf(stderr, "NOT COMPARED %s: read %zu open %lld, expected %lld\n",
                         rows, i, static_cast<long long>(open),
                         static_cast<long long>(bar.timestamp));
            return false;
        }
        ++i;
    }
    return true;
}

constexpr Evaluation call(std::size_t reads_before, int bucket_slot) {
    return {reads_before, at(bucket_slot), true};
}

bool expect_calls(const RequestHistory& host, const char* row,
                  std::initializer_list<Evaluation> expected) {
    if (host.evaluations.size() != expected.size()) {
        std::fprintf(stderr, "FAIL %s: evaluations %zu, expected %zu\n",
                     row, host.evaluations.size(), expected.size());
        std::fprintf(stderr, "NOT COMPARED %s: order of %zu evaluations against %zu expected\n",
                     row, host.evaluations.size(), expected.size());
        return false;
    }
    std::size_t i = 0;
    bool ok = true;
    for (const auto& want : expected) {
        const auto& got = host.evaluations[i];
        if (got.reads_before != want.reads_before || got.label != want.label
            || got.complete != want.complete) {
            std::fprintf(stderr,
                "FAIL %s call %zu: (reads before, label, complete) = (%zu, %lld, %d); "
                "expected (%zu, %lld, %d)\n",
                row, i, got.reads_before, static_cast<long long>(got.label), got.complete,
                want.reads_before, static_cast<long long>(want.label), want.complete);
            ok = false;
        }
        ++i;
    }
    return ok;
}

bool expect_value(const char* row, const char* field, double got, double want) {
    if (got == want) return true;
    std::fprintf(stderr, "FAIL %s: %s %g, expected %g\n", row, field, got, want);
    return false;
}

bool verdict(const char* row, bool ok) {
    if (ok) std::printf("PASS %s\n", row);
    return ok;
}

// H1: TradingView: close[1] reads the earlier bucket on this shape, measured 2026-12-08 (#1477).
// The current bucket supplies close and both buckets supply the two bar average.
bool row_h1(const RequestHistory& host, const char* row) {
    const auto& got = host.reads[3].value;
    const bool close = expect_value(row, "close", got.close, 90);
    const bool previous = expect_value(row, "close[1]", got.previous, 130);
    const bool sma = expect_value(row, "sma", got.sma, (130 + 90) / 2.0);
    return verdict(row, close && previous && sma);
}

// H2: Both buckets run in order on the same input; the next input runs neither. #1477
bool row_h2(const RequestHistory& host, const char* row) {
    return verdict(row, expect_calls(host, row, {call(1, 0), call(3, 2), call(3, 6)}));
}

// C1: A full bucket completes once and its previous close is the bucket before. #1477
bool row_c1() {
    RequestHistory host;
    if (!run(host, "C1", {bar_at(0, 110), bar_at(1, 120), bar_at(2, 130), bar_at(3, 140)})) {
        return false;
    }
    const bool calls = expect_calls(host, "C1", {call(1, 0), call(3, 2)});
    const bool previous = expect_value("C1", "close[1]", host.reads[3].value.previous, 120);
    return verdict("C1", calls && previous);
}

// C2: The next bucket's first input finishes only the bucket missing its last slot. #1477
bool row_c2() {
    RequestHistory host;
    if (!run(host, "C2", {bar_at(0, 110), bar_at(2, 130)})) return false;
    const bool calls = expect_calls(host, "C2", {call(1, 0)});
    const bool close = expect_value("C2", "close", host.reads[1].value.close, 110);
    return verdict("C2", calls && close);
}

// C3: A singleton in its first slot stays pending and the prior value holds. #1477
bool row_c3() {
    RequestHistory host;
    if (!run(host, "C3", {bar_at(0, 110), bar_at(1, 120), bar_at(2, 130), bar_at(4, 80)})) {
        return false;
    }
    const bool calls = expect_calls(host, "C3", {call(1, 0), call(3, 2)});
    const bool close = expect_value("C3", "close", host.reads[2].value.close, 120);
    return verdict("C3", calls && close);
}

// C4: After a completed bucket, a last slot singleton still completes on its own input. #1477
bool row_c4() {
    RequestHistory host;
    if (!run(host, "C4", {bar_at(0, 110), bar_at(1, 120), bar_at(3, 90), bar_at(4, 80)})) {
        return false;
    }
    const bool calls = expect_calls(host, "C4", {call(1, 0), call(2, 2)});
    const bool close = expect_value("C4", "close", host.reads[2].value.close, 90);
    return verdict("C4", calls && close);
}

bool history_rows(bool adapter) {
    RequestHistory host(adapter);
    if (!run(host, adapter ? "H1/H2 adapter" : "H1/H2 default",
             {bar_at(0, 110), bar_at(1, 120), bar_at(2, 130), bar_at(7, 90), bar_at(8, 80)})) {
        return false;
    }
    const bool h1 = row_h1(host, adapter ? "H1 adapter" : "H1 default");
    const bool h2 = row_h2(host, adapter ? "H2 adapter" : "H2 default");
    return h1 && h2;
}

}  // namespace

int main() {
    if (!row_c1() || !row_c2() || !row_c3() || !row_c4()) return 1;
    const bool default_rows = history_rows(false);
    const bool adapter_rows = history_rows(true);
    return default_rows && adapter_rows ? 0 : 1;
}
