#define PINEFORGE_TEST_ALLOCATION_BYTES
#define PINEFORGE_TEST_ALLOCATION_CENSUS
#include "global_allocation_replacement.hpp"
#include "native_auxiliary_feed_fixture.hpp"
#include <pineforge/source/pine_strategy_host.hpp>
#include <memory>

namespace {
constexpr auto window = CacheDefaults::NativeWindows{}.feed_window_bytes;

// Count only allocations made by the operation, excluding caller storage.
template<class F>
std::size_t retained(F operation) {
    const auto before = global_allocation::live_bytes;
    global_allocation::recording = true;
    operation();
    global_allocation::recording = false;
    return global_allocation::live_bytes - before;
}

struct Host final : source::PineStrategyHost {
    Host() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_type("crypto");
        configure_pine_strategy(source::PineStrategyConfig{});
    }
    void configure_security_evaluators() override {
        security_eval_states_.clear();
        register_security_eval(0, "1", input_tf_, false, false);
    }
    void evaluate_security(int, const Bar& bar, bool complete) override {
        if (complete) {
            ++seen;
            last = bar.close;
        }
    }
    void on_source_bar(const Bar&) override {}
    using PineStrategyHost::prepare_aux_security_feed_ranges;
    using PineStrategyHost::release_aux_security_feed_ranges;
    using PineStrategyHost::aux_security_digest_;
    using PineStrategyHost::aux_security_chart_begin_;
    using PineStrategyHost::aux_security_chart_end_;
    int seen = 0;
    double last = 0;
};

void installed() {
    scenario = "installed rows and chart offsets";
    constexpr int count = 500000;
    auto rows = minute_bars(origin_ms(), count);
    std::vector<Bar> chart;
    for (int i = 0; i < count; i += 5)
        chart.push_back(hand_aggregate(rows, i, 5, rows[i].timestamp));
    Host host;
    CHECK(retained([&] { CHECK(host.set_aux_security_feed(rows.data(), count, "1")); })
          < 2 * window);
    CHECK(retained([&] { host.prepare_aux_security_feed_ranges(chart.data(), count / 5, "5"); })
          < 3 * window);
    {
        auto reference = std::make_unique<Host>();
        CacheDefaults::NativeWindows limits;
        limits.feed_window_bytes = rows.size() * sizeof(Bar);
        CacheDefaults{}.apply_native(*reference, limits);
        CHECK(reference->set_aux_security_feed(rows.data(), count, "1"));
        reference->prepare_aux_security_feed_ranges(chart.data(), count / 5, "5");
        CHECK(host.aux_security_digest_ == reference->aux_security_digest_);
        for (auto i : {99999, 0, 8192, 511, 512, 8191}) {
            CHECK(host.aux_security_chart_begin_[i] == static_cast<std::size_t>(i * 5));
            CHECK(host.aux_security_chart_end_[i] == static_cast<std::size_t>(i * 5 + 5));
        }
    }
    host.release_aux_security_feed_ranges();
    const double expected = rows[4999].close;
    rows[4999].close = -1;
    for (int run = 0; run != 2; ++run) {
        host.seen = 0;
        host.run(chart.data(), 1000, "5", "5");
        CHECK(host.last_error().empty());
        CHECK(host.seen == 5000 && host.last == expected);
    }
    rows[4999].close = expected;
    CHECK(retained([&] { CHECK(host.set_aux_security_finer_feed(rows.data(), count, "30S")); })
          < 2 * window);
    CHECK(retained([&] { host.prepare_aux_security_feed_ranges(chart.data(), count / 5, "5"); })
          < 5 * window);
    const Bar* borrowed = nullptr;
    int n = 0;
    host.source_aux_security_input_view(borrowed, n);
    host.release_aux_security_feed_ranges();
    CHECK(n == count && borrowed && borrowed[4999].close == expected);
}

void live() {
    scenario = "future rows outlive both cursors";
    const auto feed = minute_bars(origin_ms(), 15 * 402);
    const auto inputs = quarter_bars_over(feed, 402);
    auto spec = base_spec("aux-window");
    spec.auxiliary_feed = minute_feed({feed.begin(), feed.begin() + 15});
    spec.subscriptions.push_back(series("1", NativeSeriesSource::AuxiliaryFeed));
    spec.subscriptions.push_back(series("5", NativeSeriesSource::AuxiliaryFeed, true));
    FeedHost host;
    CHECK(host.configure_native(spec).status == NativeSetupStatus::Applied);
    CHECK(host.stream_begin(inputs.data(), 1, "15", "15"));
    CHECK(retained([&] { CHECK(host.append_auxiliary_bars(feed.data() + 15, 6000)); })
          < 2 * window + detail::ScratchRun::share(CacheDefaults::default_history_bytes));
    for (int i = 1; i <= 400; ++i) CHECK(host.stream_push_bar(inputs[i]));
    CHECK(host.append_auxiliary_bars_result(feed.data() + 6014, 1).error
          == NativeAuxiliaryAppendError::UnorderedBars);
    CHECK(host.append_auxiliary_bars(feed.data() + 6015, 15));
    CHECK(host.stream_push_bar(inputs.back()));
    CHECK(host.stream_end(false));
    CHECK(host.deliveries.size() == 402 * 18);
    for (const auto& d : host.deliveries) {
        const auto index = static_cast<std::size_t>((d.bar.timestamp - origin_ms()) / kMinute);
        const auto width = d.subscription ? 5u : 1u;
        CHECK(index + width <= feed.size());
        if (index + width <= feed.size())
            check_bucket(d.bar, hand_aggregate(feed, index, width, d.bar.timestamp), "live");
    }
}
} // namespace

int main() {
    installed();
    live();
    return failures != 0;
}
