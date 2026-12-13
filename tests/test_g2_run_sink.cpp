// SPDX-License-Identifier: Apache-2.0
// test_report_sink_failure_source: a completed trade meets a closed reader.
#include "report_sink_failure_fixture.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <fcntl.h>
#include <iostream>
#include <string>

namespace {
using namespace cr150_w1;

class Writer final : public pineforge::source::PineStrategyHost {
    Socket& sink_;
    std::string entry_;

public:
    int callbacks = 0;

    explicit Writer(Socket& sink) : sink_(sink) {
        pineforge::source::PineStrategyConfig config;
        config.process_orders_on_close = true;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        set_trade_history_streamable(true);
    }

    void on_source_bar(const pineforge::Bar&) override {
        const int i = pine_bar_index();
        ++callbacks;
        if (i % 4 == 0) {
            // The first T row exceeds the write buffer, but fits the line
            // limit. Later round trips let the engine seal that row in-run.
            if (i == 0) sink_.close_peer();
            entry_ = i == 0 ? std::string(64 * 1024 + 1, 't') : "later";
            strategy_entry(entry_, true);
        } else if (i % 4 == 1) {
            strategy_close(entry_);
        }
    }
};

void closed_report_reader() {
    static_assert(pineforge::source::order_machine_decides);
    Socket sink;
    Writer host(sink);
    install_fd(host, sink.writer.value);
    const auto bars = tape(64);
    run(host, bars);

    // report_sink.h:41 (borrowed fd), :56 and :60 (failed write),
    // :72 (no digest or completion); run_failure.hpp:7 (typed arguments).
    expect_engine_failure(host, reason_args("sink_peer_closed"));
    require(host.closed_trade_count() > 0 && host.callbacks < static_cast<int>(bars.size()),
            "NOT COMPARED: expected at least one trade and fewer than " +
            std::to_string(bars.size()) + " callbacks, got " +
            std::to_string(host.closed_trade_count()) + " trades and " +
            std::to_string(host.callbacks) + " callbacks");
    require(::fcntl(sink.writer.value, F_GETFD) >= 0, "run closed the borrowed writer");
}
} // namespace

int main() {
    try {
        closed_report_reader();
    } catch (const std::exception& error) {
        std::cerr << "closed report reader: " << error.what() << '\n';
        return 1;
    }
}
