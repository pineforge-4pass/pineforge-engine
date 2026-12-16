// SPDX-License-Identifier: Apache-2.0
#include "report_sink_failure_fixture.hpp"
#include <pineforge/source/pine_strategy_host.hpp>

#include <iostream>
#include <string>

namespace {
using namespace cr150_w1;

class Reader final : public pineforge::source::PineStrategyHost {
public:
    Reader() {
        pineforge::source::PineStrategyConfig config;
        config.process_orders_on_close = false;
        configure_pine_strategy(config);
        set_syminfo_timezone("UTC");
        set_syminfo_session("24x7");
        set_syminfo_mintick(0.25);
        set_trade_history_streamable(true);
    }

    int callbacks = 0;
    std::size_t closes = 0;
    int receipt_status = -1;
    pf_report_sink_receipt_v1 during{sizeof during, 1};

    void on_source_bar(const pineforge::Bar&) override {
        ++callbacks;
        const int i = pine_bar_index();
        // The closes fill at the opens of bars 2, 5 and 8. At the third
        // publication only the first row is outside the protected tail.
        if (i == 8) {
            closes = closed_trade_count();
            receipt_status = report_sink_receipt_v1(&during);
        } else if (i < 8) {
            if (i % 3 == 0) strategy_entry("lot", true);
            if (i % 3 == 1) strategy_close("lot");
        }
    }
};

void first_row_during_run() {
    Socket sink;
    Reader host;
    install_fd(host, sink.writer.value);
    const auto bars = tape(12);
    run(host, bars);
    require(host.last_run_status() == 0 && host.last_error().empty()
                && host.callbacks == static_cast<int>(bars.size()),
            "NOT COMPARED: expected successful run with 12 callbacks, got status " +
            std::to_string(host.last_run_status()) + " and " + std::to_string(host.callbacks) +
            " callbacks: " + host.last_error());
    require(host.closes == 3 && host.receipt_status == 0 && !host.during.complete,
            "NOT COMPARED: expected 3 closes, receipt status 0 and complete 0, got " +
            std::to_string(host.closes) + ", " + std::to_string(host.receipt_status) +
            ", " + std::to_string(host.during.complete));
    // The writer buffers small rows. Its public cursor advances on write_t.
    require(host.during.count_t == 1, "expected 1 trade row during bar 8, got " +
            std::to_string(host.during.count_t));
}
} // namespace

int main() {
    try {
        first_row_during_run();
    } catch (const std::exception& error) {
        std::cerr << "in-run trade row: " << error.what() << '\n';
        return 1;
    }
}
