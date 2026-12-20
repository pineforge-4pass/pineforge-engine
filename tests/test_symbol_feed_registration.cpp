#include <pineforge/source/pine_strategy_host.hpp>

#include <cstdint>
#include <stdexcept>
#include <string>

namespace {
using namespace pineforge;

const Bar chart{10, 10, 10, 10, 1, 1735689600000LL};
const Bar other{42, 42, 42, 42, 1, chart.timestamp};
const std::int64_t end_ms = chart.timestamp + 60000;
const double volume_delta = 7;

void require(bool ok, const char* reason) {
    if (!ok) throw std::runtime_error(reason);
}

struct Host final : source::PineStrategyHost {
    Host() {
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_string("tickerid", "SYN:CHART");
    }

    bool installed(const std::string& symbol, const std::string& tf,
                   const char* column = nullptr) const {
        const auto key = resolve_symbol_key(symbol);
        for (const auto& feed : symbol_feeds_) {
            if (feed.instrument != key || feed.tf != tf) continue;
            if (!column) return true;
            for (const auto& named : feed.columns)
                if (named.name == column) return true;
        }
        return false;
    }

    int calls = 0;
    bool first = false, second = false, column = false, unexpected = false;
    bool interrupt = false, delivered = false;

    void configure_security_evaluators() override {
        security_eval_states_.clear();
        ++calls;
        delivered = false;
        first = installed("SYN:A", "1");
        second = installed("SYN:B", "1");
        column = installed("syn:b", "1", "delta");
        unexpected = installed("SYN:B", "5") || installed("SYN:C", "1")
            || installed("SYN:A", "1", "delta") || installed("SYN:B", "1", "other");
        if (interrupt) throw std::runtime_error("interrupted registration");
        if (column) register_security_eval(0, "syn:b", "1", input_tf_, false, false, false);
    }

    void evaluate_security(int site, const Bar& bar, bool) override {
        delivered = bar.close == other.close && security_column_value(site, "delta") == volume_delta;
    }
    void on_source_bar(const Bar&) override {}

    void start() { run(&chart, 1, "1", "1", false); }
};

void with_feeds(bool borrowed) {
    Host host;
    require(host.set_symbol_feed("SYN:A", "1", &chart, &end_ms, 1), "first feed");
    require(borrowed ? host.set_symbol_feed_borrowed("SYN:B", "1", &other, &end_ms, 1)
                     : host.set_symbol_feed("SYN:B", "1", &other, &end_ms, 1), "second feed");
    require(host.set_symbol_feed_column("SYN:B", "1", "delta", &volume_delta, 1), "column");
    for (int i = 1; i <= 2; ++i) {
        host.start();
        require(host.calls == i && host.first && host.second, "registration lost a feed");
        require(host.column && !host.unexpected, "wrong feed, timeframe or column");
        require(host.last_error().empty() && host.delivered, "registered column was not delivered");
    }
    host.interrupt = true;
    host.start();
    const auto state = host.native_state();
    // Batch preparation records the error and suppresses delivery. The
    // completed batch keeps its feeds and permits another configuration.
    require(host.calls == 3 && host.first && host.second && host.column && !host.delivered
            && host.last_error() == "interrupted registration"
            && state.kind == NativeLifecycleKind::Completed
            && state.completion == NativeCompletion::BatchComplete
            && state.spec && state.spec->instrument_feeds.size() == 2, "lost feeds on exception");
    const auto& feeds = state.spec->instrument_feeds;
    require(feeds[0].instrument == "SYN:A" && feeds[0].bars.at(0).close == chart.close
            && feeds[1].instrument == "SYN:B" && feeds[1].columns.at(0).name == "delta"
            && feeds[1].columns.at(0).values.at(0) == volume_delta, "incomplete feed after throw");
    host.interrupt = false;
    host.start();
    require(host.calls == 4 && host.last_error().empty() && host.delivered, "retry after throw");
}
} // namespace

int main() {
    with_feeds(false);
    with_feeds(true);
    Host empty;
    empty.start();
    require(empty.calls == 1 && empty.last_error().empty() && !empty.first && !empty.second
            && !empty.column && !empty.unexpected && !empty.delivered, "empty directory");
}
