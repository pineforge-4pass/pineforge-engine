#include <pineforge/detail/scratch_file.hpp>
#include <pineforge/native_host.hpp>

#include <cstdint>
#include <iostream>
#include <vector>

namespace {
using namespace pineforge;
using detail::ScratchRun;

// ScratchFile::storage_bytes() reads Part::size for a shared file. The
// consumer hides the file itself. Read that same field on the one tagged
// native row file in each run, without counting other users of the disk.
struct Head {
    using Pointer = ScratchRun::Part* ScratchRun::*;
    friend Pointer member(Head);
};
template<Head::Pointer P>
struct Reader { friend Head::Pointer member(Head) { return P; } };
template struct Reader<&ScratchRun::head_>;

struct Bytes {
    std::uint64_t size = 0;
    std::uint64_t reserved = 0;
    int files = 0;
};

Bytes file_bytes() {
    const auto run = ScratchRun::current();
    if (!run) return {};
    Bytes bytes;
    for (auto* p = run.get()->*member(Head{}); p; p = p->next) {
        if (p->io_class != 1) continue;
        ++bytes.files;
        bytes.size += p->size;
        bytes.reserved += p->reserved;
    }
    return bytes;
}

constexpr int tail = 64;
constexpr int lag = tail + 1;
constexpr int pending = 96;

Bar minute(int i) {
    const double value = 100.0 + i;
    return {value, value, value, value, 1, 1704067200000LL + i * 60000LL};
}

struct Host final : NativeStrategyHost {
    bool stream;
    int sample_at;
    int delivered = 0;
    bool ordered = true;
    Bytes bytes;

    Host(bool live, int n) : stream(live), sample_at(live ? n : n - 2 * pending) {}

    void on_native_input(const Bar&, const NativeInputContext& context) override {
        // This callback precedes delivery for the current input.
        if (context.input_index == sample_at) {
            ordered &= delivered == (stream ? 2 * sample_at : sample_at / 2);
            bytes = file_bytes();
        }
    }
    void on_native_timeframe_bar(const Bar& bar, const NativeTimeframeBarContext& ctx) override {
        const int first = stream ? delivered : 2 * delivered;
        const int last = stream ? first : first + 1;
        ordered &= bar.timestamp == minute(first).timestamp && bar.open == minute(first).open
            && bar.close == minute(last).close && bar.volume == last - first + 1
            && ctx.delivered_at_ms == minute(first - first % 2).timestamp;
        ++delivered;
    }
    void on_native_bar(const Bar&, const NativeDecisionContext&) override {}
};

bool live_feed(Host& host, int n) {
    const auto warmup = minute(0);
    if (!host.stream_begin(&warmup, 1, "2", "2")) return false;
    // The first tail of minutes was declared at begin. Top up to the
    // same unread suffix after every two-minute input, including the last.
    int next = tail;
    for (int i = 1; i < n; ++i) {
        const int end = 2 * (i + 1) + lag;
        Bar more[5];
        for (int j = next; j < end; ++j) more[j - next] = minute(j);
        if (!host.append_auxiliary_bars(more, end - next)
            || !host.stream_push_bar(minute(2 * i))) return false;
        next = end;
    }
    // Sample before the first drain, then prove the unread suffix survived.
    for (int i = 2 * n; i < next; i += 2)
        if (!host.stream_push_bar(minute(i))) return false;
    return host.stream_end(false);
}

Bytes measure(bool stream, int n) {
    ScratchRun::IoCounter files[] = {{"pineforge-native-rows"}};
    ScratchRun::IoScope tag(files);
    Host host(stream, n);
    CacheDefaults::NativeWindows windows;
    windows.subscription_cache_bytes = tail * 80; // ProjectedBucket
    windows.feed_window_bytes = tail * sizeof(Bar);
    CacheDefaults cache;
    // One eighth goes to the shared scratch cache: 64 KiB, well below
    // either file at N on the original implementation.
    cache.ta_history_pages = CacheCapacity{512 * 1024};
    cache.apply_native(host, windows);
    NativeRunSpec spec;
    spec.identity = {"retirement", 1};
    spec.input_tf = spec.script_tf = stream ? "2" : "1";
    spec.timezone = "UTC";
    spec.session = "24x7";
    spec.tickerid = "sample";
    spec.initial_capital = 10000;
    spec.point_value = spec.account_fx = 1;
    spec.price_tick = 0.01;
    NativeTimeframeSubscription series;
    series.tf = stream ? "1" : "2";
    series.lookahead = !stream;
    if (stream) {
        series.source = NativeSeriesSource::AuxiliaryFeed;
        auto& feed = spec.auxiliary_feed.emplace();
        feed.tf = "1";
        for (int i = 0; i < tail; ++i) feed.bars.push_back(minute(i));
    }
    spec.subscriptions.push_back(series);
    bool ok = host.configure_native(spec).status == NativeSetupStatus::Applied;
    if (ok && stream) {
        ok = live_feed(host, n);
    } else if (ok) {
        std::vector<Bar> input;
        input.reserve(n);
        for (int i = 0; i < n; ++i) input.push_back(minute(i));
        host.run(input.data(), n);
        ok = host.native_state().kind == NativeLifecycleKind::Completed;
    }
    const int expected = stream ? 2 * n + lag : n / 2;
    if (!ok || !host.ordered || host.delivered != expected || host.bytes.files != 1 || !host.bytes.size
            || host.bytes.reserved < host.bytes.size) {
        std::cerr << "NOT COMPARED: " << (stream ? "feed" : "periods") << " inputs=" << n
                  << " expected one nonempty file and " << expected
                  << " ordered deliveries, got files=" << host.bytes.files << " bytes=" << host.bytes.size
                  << " reserved=" << host.bytes.reserved << " rows=" << host.delivered
                  << " ordered=" << host.ordered << " completed=" << ok << ' ' << host.last_error() << '\n';
        return {};
    }
    return host.bytes;
}

bool compare(const char* name, bool stream, int n) {
    const auto a = measure(stream, n);
    const auto b = measure(stream, 2 * n);
    if (!a.size || !b.size) return false;
    const bool flat = a.size == b.size && a.reserved == b.reserved;
    const bool doubled = b.size == 2 * a.size && b.reserved == 2 * a.reserved;
    std::cout << name << " N=" << n << " bytes=" << a.size << " reserved=" << a.reserved
              << " 2N=" << 2 * n << " bytes=" << b.size << " reserved=" << b.reserved
              << (flat ? " PASS" : doubled ? " FAIL doubled" : " FAIL")
              << '\n';
    return flat;
}
} // namespace

int main() {
    // Full file blocks at both scales, with one or two periods in the
    // resident tail for lookahead and one resident minute for the stream.
    const bool periods = compare("periods", false, 2048 * tail + 2);
    const bool feed = compare("feed", true, 2048 * tail);
    return periods && feed ? 0 : 1;
}
