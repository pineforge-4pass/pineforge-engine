// A host's trades and profit must be its own, even when another host uses
// the same thread or takes its place in storage. Compare each stream to a
// solo stream and each rebuilt host to a solo batch: only batches use the
// series of account rates.
#include <pineforge/source/pine_strategy_host.hpp>
#include "lot_extremes.hpp"
#include "native_event_rows_fixture.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <iterator>
#include <new>
#include <string>
#include <vector>

using namespace pineforge;

namespace {

int passed = 0;
int failed = 0;

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (cond) {                                                              \
            ++passed;                                                            \
        } else {                                                                 \
            ++failed;                                                            \
            std::fprintf(stderr, "CHECK FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
        }                                                                        \
    } while (0)

constexpr std::int64_t kT0 = 1704067200000LL;  // 2024-01-01 00:00 UTC
constexpr std::int64_t kMinute = 60000;
constexpr int kBars = 160;
constexpr int kWarmup = 20;
constexpr double kTick = 0.01;
constexpr std::int64_t kStamps[] = {kT0, kT0 + 60 * kMinute, kT0 + 110 * kMinute};
constexpr double kRates[] = {1.0, 1.25, 0.8};

struct Fnv {
    std::uint64_t h = 1469598103934665603ULL;
    void bytes(const void* p, std::size_t n) {
        const auto* c = static_cast<const unsigned char*>(p);
        for (std::size_t i = 0; i < n; ++i) {
            h ^= c[i];
            h *= 1099511628211ULL;
        }
    }
    template <class T> void v(T x) { bytes(&x, sizeof x); }
};

class ViewHost : public source::PineStrategyHost {
public:
    ViewHost(int variant, bool fx_series) : variant_(variant), fx_series_(fx_series) {
        source::PineStrategyConfig config;
        config.initial_capital = 100000;
        config.default_qty_type = static_cast<int>(QtyType::PERCENT_OF_EQUITY);
        config.default_qty_value = 10;
        config.pyramiding = 3;
        config.commission_type = static_cast<int>(CommissionType::PERCENT);
        config.commission_value = 0.1;
        configure_pine_strategy(config);
        fixture_retain_all_events();
        syminfo_mintick_ = kTick;
        // A staged series is batch-only (streaming refuses the setter
        // ingress); a streamed host reads the scalar through the same lookup.
        if (fx_series) set_account_currency_fx_series(kStamps, kRates, std::size(kRates));
    }

    void follow(const std::vector<Bar>& bars) { tape_ = &bars; }

    void on_source_bar(const Bar&) override {
        const int i = bars_++;
        check_open_lots(i);
        if (i % 7 == variant_) strategy_entry("L", true);
        if (i % 11 == 3 + variant_) strategy_close("L", "close-L");
        if (variant_ == 1 && i % 13 == 5) strategy_entry("S", false);
        if (variant_ == 1 && i % 17 == 9) strategy_close("S", "close-S");
    }

    std::string fingerprint() const {
        Fnv f;
        for (const Trade& t : trades_) {
            f.v(t.entry_time);
            f.v(t.exit_time);
            f.v(t.entry_price);
            f.v(t.exit_price);
            f.v(t.qty);
            f.v(t.pnl);
            f.v(t.commission);
            f.v(t.is_long);
        }
        char text[200];
        std::snprintf(text, sizeof text, "trades=%zu fnv=%016llx net=%.17g",
                      trades_.size(), static_cast<unsigned long long>(f.h), net_profit_sum_);
        return std::string(text) + " error='" + last_error() + "'";
    }

    void check_lots(const std::string& run, const std::vector<Bar>& bars) const {
        // These orders fill at the open, before the account looks. The new
        // lot sees that bar; the closed slice misses the exit bar. A lot
        // still held sees the last close.
        for (int i = 0; i < report_trade_count(); ++i) {
            const Trade t = get_report_trade(i);
            const int end = t.open_at_end ? static_cast<int>(bars.size()) : t.exit_bar_index;
            compare(run + " trade " + std::to_string(i), bars, t.entry_bar_index, end,
                    {t.entry_price, t.is_long ? t.qty : -t.qty, t.entry_commission},
                    {t.max_runup, t.max_drawdown});
        }
    }

private:
    // At a bar's calculation an open lot has seen all of its prices.
    void check_open_lots(int bar) const {
        for (int i = 0; i < static_cast<int>(pyramid_entries_.size()); ++i)
            compare("bar " + std::to_string(bar) + " open " + std::to_string(i), *tape_,
                    open_trade_entry_bar_index(i), bar + 1,
                    {open_trade_entry_price(i), open_trade_size(i), open_trade_commission(i)},
                    {open_trade_max_runup(i), open_trade_max_drawdown(i)});
    }

    // With the bars from `first` on and before `end`, all that the lot has seen.
    void compare(const std::string& row, const std::vector<Bar>& bars, int first, int end,
                 lot_extremes::Slice lot, lot_extremes::Extremes got) const {
        if (first < 0 || first > end || end > static_cast<int>(bars.size())) {
            std::fprintf(stderr, "%s NOT COMPARED: bars [%d,%d) of %zu\n",
                         row.c_str(), first, end, bars.size());
            ++failed;
            return;
        }
        lot_extremes::Path path;
        for (int j = first; j < end; ++j) {
            const auto& b = bars[j];
            const auto next = std::upper_bound(std::begin(kStamps), std::end(kStamps), b.timestamp);
            const double rate = fx_series_ && next != kStamps ? kRates[next - kStamps - 1] : 1.0;
            // Choose the nearer end before rounding prints to ticks
            // (docs/order-machine.md, "The way through a bar").
            const bool low_first = b.open - b.low <= b.high - b.open;
            for (double price : {b.open, low_first ? b.low : b.high,
                                 low_first ? b.high : b.low, b.close})
                path.push_back({std::floor(price / kTick + 0.5) * kTick, rate});
        }
        // The fee per unit and the reported money each round to ten
        // significant digits (docs/order-machine.md, "Money").
        CHECK(lot_extremes::check(row, path, 0, lot, got, 1e-9));
    }

    int variant_ = 0;
    bool fx_series_;
    const std::vector<Bar>* tape_ = nullptr; // the bars that the run is given
    int bars_ = 0;
};

// Two distinct dynamic types over the same behaviour family.
class HostA final : public ViewHost {
public:
    explicit HostA(bool fx_series) : ViewHost(0, fx_series) {}
};
class HostB final : public ViewHost {
public:
    explicit HostB(bool fx_series) : ViewHost(1, fx_series) {}
};

std::vector<Bar> tape() {
    std::vector<Bar> bars;
    std::uint64_t state = 0x2545F4914F6CDD1DULL;
    double price = 100.0;
    for (int i = 0; i < kBars; ++i) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        const double step = (static_cast<double>(state % 2001) - 1000.0) / 1000.0;
        const double open = price;
        const double close = std::max(20.0, price + step);
        const double high = std::max(open, close) + 0.35;
        const double low = std::min(open, close) - 0.35;
        bars.push_back(Bar{open, high, low, close, 10.0, kT0 + i * kMinute});
        price = close;
    }
    return bars;
}

void batch(ViewHost& host, const std::vector<Bar>& bars) {
    host.follow(bars);
    host.run(bars.data(), static_cast<int>(bars.size()), "1", "1");
}

bool open_stream(ViewHost& host, const std::vector<Bar>& bars) {
    host.follow(bars);
    return host.stream_begin(bars.data(), kWarmup, "1", "1");
}

struct Pinned {
    const char* run;
    const char* fingerprint;
};

#include "test_adapter_host_view_memo_data.hpp"

struct Observation {
    std::string fingerprint;
    std::uint64_t events, state;

    // Compare the full state only between hosts in this build.
    bool operator==(const Observation& other) const {
        return fingerprint == other.fingerprint && events == other.events && state == other.state;
    }
};
std::size_t recorded = 0;

Observation record(const std::string& run, const ViewHost& host, const std::vector<Bar>& bars) {
    host.check_lots(run, bars);
    Observation row{host.fingerprint(), event_rows::record(host.native_events(0)).digest,
                    host.broker_state_hash()};
    const auto i = recorded++;
    CHECK(i < std::size(kPinned));
    if (i < std::size(kPinned)) {
        CHECK(run == kPinned[i].run);
        if (row.fingerprint != kPinned[i].fingerprint)
            std::fprintf(stderr, "%s: expected %s, got %s\n", run.c_str(), kPinned[i].fingerprint,
                         row.fingerprint.c_str());
        CHECK(row.fingerprint == kPinned[i].fingerprint);
    }
    return row;
}

void solo_runs(const std::vector<Bar>& bars, Observation& batch_a, Observation& batch_b,
               Observation& stream_a, Observation& stream_b) {
    {
        HostA a(true);
        batch(a, bars);
        batch_a = record("batch/A", a, bars);
    }
    {
        HostB b(true);
        batch(b, bars);
        batch_b = record("batch/B", b, bars);
    }
    {
        HostA a(false);
        CHECK(open_stream(a, bars));
        for (int i = kWarmup; i < kBars; ++i) CHECK(a.stream_push_bar(bars[i]));
        CHECK(a.stream_end(false));
        stream_a = record("stream/A", a, bars);
    }
    {
        HostB b(false);
        CHECK(open_stream(b, bars));
        for (int i = kWarmup; i < kBars; ++i) CHECK(b.stream_push_bar(bars[i]));
        CHECK(b.stream_end(false));
        stream_b = record("stream/B", b, bars);
    }
}

// Two live hosts of different types, their bars pushed alternately: every bar
// of one is followed by a bar of the other on the same thread.
void interleaved(const std::vector<Bar>& bars, const Observation& stream_a,
                 const Observation& stream_b) {
    HostA a(false);
    HostB b(false);
    CHECK(open_stream(a, bars));
    CHECK(open_stream(b, bars));
    for (int i = kWarmup; i < kBars; ++i) {
        CHECK(a.stream_push_bar(bars[i]));
        CHECK(b.stream_push_bar(bars[i]));
    }
    CHECK(a.stream_end(false));
    CHECK(b.stream_end(false));
    CHECK(record("interleaved/A", a, bars) == stream_a);
    CHECK(record("interleaved/B", b, bars) == stream_b);
}

// Three live hosts, two of one type, in a round robin.
void round_robin(const std::vector<Bar>& bars, const Observation& stream_a,
                 const Observation& stream_b) {
    HostA a1(false);
    HostB b(false);
    HostA a2(false);
    ViewHost* hosts[] = {&a1, &b, &a2};
    for (ViewHost* host : hosts) CHECK(open_stream(*host, bars));
    for (int i = kWarmup; i < kBars; ++i) {
        for (ViewHost* host : hosts) CHECK(host->stream_push_bar(bars[i]));
    }
    for (ViewHost* host : hosts) CHECK(host->stream_end(false));
    CHECK(record("round_robin/A1", a1, bars) == stream_a);
    CHECK(record("round_robin/B", b, bars) == stream_b);
    CHECK(record("round_robin/A2", a2, bars) == stream_a);
}

// One block of storage, rebuilt as A, B, A, B: each host lives at the address
// the previous one, of the other type, died at.
void rebuilt_in_place(const std::vector<Bar>& bars, const Observation& batch_a,
                      const Observation& batch_b) {
    const std::size_t size = std::max(sizeof(HostA), sizeof(HostB));
    const std::size_t align = std::max(alignof(HostA), alignof(HostB));
    void* storage = ::operator new(size, std::align_val_t{align});
    for (int round = 0; round < 4; ++round) {
        ViewHost* host = nullptr;
        if (round % 2 == 0) {
            host = new (storage) HostA(true);
        } else {
            host = new (storage) HostB(true);
        }
        CHECK(static_cast<void*>(host) == storage);
        batch(*host, bars);
        const auto result = record("rebuilt/" + std::to_string(round), *host, bars);
        host->~ViewHost();
        CHECK(result == (round % 2 == 0 ? batch_a : batch_b));
    }
    ::operator delete(storage, std::align_val_t{align});
}

}  // namespace

int main() {
    const auto bars = tape();
    Observation batch_a, batch_b, stream_a, stream_b;
    solo_runs(bars, batch_a, batch_b, stream_a, stream_b);
    interleaved(bars, stream_a, stream_b);
    round_robin(bars, stream_a, stream_b);
    rebuilt_in_place(bars, batch_a, batch_b);
    // The two classes do trade, and differently: the witness is not vacuous.
    CHECK(batch_a.fingerprint != batch_b.fingerprint);
    CHECK(batch_a.fingerprint.rfind("trades=0 ", 0) != 0);
    CHECK(batch_b.fingerprint.rfind("trades=0 ", 0) != 0);
    CHECK(recorded == std::size(kPinned));
    std::printf("test_adapter_host_view_memo: %d passed, %d failed\n", passed, failed);
    return failed == 0 ? 0 : 1;
}
