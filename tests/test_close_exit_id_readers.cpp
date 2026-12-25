#include <pineforge/pineforge.h>
#include <pineforge/source/pine_strategy_host.hpp>
#include <pineforge/trade_text_source.hpp>

#include "../src/trade_text_writer.hpp"
#include "report_sink_failure_fixture.hpp"

#include <cerrno>
#include <iomanip>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace {
using namespace pineforge;
using Host = source::PineStrategyHost;
constexpr double missing = std::numeric_limits<double>::quiet_NaN();

struct Example {
    const char* name;
    const char* shown;
    void (*close)(Host&, const std::string&) = nullptr;
    void (*limit)(Host&) = nullptr;
    double units = 1;
    Bar move{100, 100, 90, 90, 1, 180000};
    const char* default_comment = shown;
};

const Example examples[] = {
    {"one entry", "Close entry(s) order lot",
        [](Host& h, const std::string& note) { h.strategy_close("lot", note); }},
    {"whole position", "Close position order",
        [](Host& h, const std::string& note) { h.strategy_close_all(note); }},
    {"exit order", "stop", [](Host& h, const std::string& note) {
        h.strategy_exit("stop", "lot", missing, 95, missing, missing, missing, 100, note);
    }},
    {"exit order named like a margin call", "Close position order", [](Host& h, const std::string& note) {
        h.strategy_exit("Close position order", "lot", missing, 95, missing, missing, missing, 100, note);
    }},
    {"turn", "turn", [](Host& h, const std::string& note) {
        h.strategy_entry("turn", false, missing, missing, 1, note);
    }},
    {"margin call", "Close position order",
        nullptr, nullptr, 10, {80, 80, 80, 80, 1, 180000}, "Margin call"},
    {"daily loss", "Close Position (Max intraday Loss)", nullptr,
        [](Host& h) { h.set_pine_risk_max_intraday_loss(5, false); }},
    {"fill cap", "Close Position (Max number of filled orders in one day)", nullptr,
        [](Host& h) { h.set_pine_risk_max_intraday_filled_orders(1); }},
};

struct Book final : Host {
    const Example& example;
    const std::string note;
    Book(const Example& example, const char* note) : example(example), note(note) {
        source::PineStrategyConfig config;
        config.initial_capital = 550;
        config.margin_long = config.margin_short = 50;
        configure_pine_strategy(config);
        set_syminfo_mintick(1);
        set_syminfo_metadata("qty_step", 1);
    }

    void on_source_bar(const Bar&) override {
        if (example.limit) example.limit(*this);
        // Account closes supply their own reason. Only the opening order
        // can take a script comment in those examples.
        if (pine_bar_index() == 0) strategy_entry("lot", true, missing, missing, example.units, note);
        if (pine_bar_index() == 1 && example.close) example.close(*this, note);
    }

    using Host::closed_trade_exit_comment;
    using Host::closed_trade_exit_comment_equals;
    using Host::closed_trade_exit_id;
    using Host::closed_trade_exit_id_equals;
    const TradeLedger& ledger() const { return trades_; }
};

template<class T, class U>
void require(const char* field, const T& got, const U& expected) {
    if (got == expected) return;
    std::ostringstream message;
    message << field << " '" << got << "', expected '" << expected << "'";
    throw std::runtime_error(message.str());
}

struct Exit {
    std::string id;
    std::string comment;
};

Exit exit_text(const report::TradeSourceV1& source) {
    const auto read = [&](report::TradeTextV1 field) {
        std::string text(source.text_size(0, field), '\0');
        require("exit text bytes", source.read_text(0, field, 0, text.data(), text.size()), text.size());
        return text;
    };
    return {read(report::TradeTextV1::ExitId), read(report::TradeTextV1::ExitComment)};
}

// The first trade is the only close. A turn or a partial sale also has
// an open mark. Only the companion puts an entry comment between the two fields.
Exit first_exit(const std::string& bytes, int comment_offset) {
    std::istringstream input(bytes);
    std::string line;
    while (std::getline(input, line)) {
        if (line.compare(0, 5, "[\"T\",") != 0) continue;
        const std::string entry = ",\"lot\",";
        const auto at = line.find(entry);
        require("entry id present", at != std::string::npos, true);
        std::istringstream fields(line.substr(at + entry.size()));
        Exit exit;
        fields >> std::quoted(exit.id);
        for (int i = 0; i < comment_offset; ++i) {
            require("text separator", fields.get(), int(','));
            require("quoted text", fields.peek(), int('"'));
            fields >> std::quoted(exit.comment);
        }
        require("exit comment complete", fields.fail(), false);
        return exit;
    }
    throw std::runtime_error("found 0 trade rows, expected at least 1");
}

struct Report {
    ReportC value{};
    ~Report() { BacktestEngine::free_report(&value); }
};

Exit sink_exit(Book& book, cr150_w1::Socket& socket) {
    Report report;
    book.fill_report(&report.value);
    pf_report_sink_receipt_v1 receipt{};
    receipt.struct_size = sizeof receipt;
    receipt.version = 1;
    require("sink receipt", book.report_sink_receipt_v1(&receipt), 0);
    require("sink complete", receipt.complete, 1u);
    require("sink trade count", receipt.count_t, report.value.total_trades);
    socket.writer.reset();
    std::string bytes;
    char buffer[4096];
    for (;;) {
        const auto count = ::read(socket.reader.value, buffer, sizeof buffer);
        if (count < 0 && errno == EINTR) continue;
        if (count < 0) throw std::runtime_error("sink read failed, expected trade bytes");
        if (!count) break;
        bytes.append(buffer, count);
    }
    return first_exit(bytes, 1);
}

Exit c_exit(BacktestEngine& book) {
    const auto* id = strategy_closed_trade_exit_id(&book, 0);
    require("C exit id present", id != nullptr, true);
    const auto* comment = strategy_closed_trade_exit_comment(&book, 0);
    require("C exit comment present", comment != nullptr, true);
    return {id, comment};
}

void one_row(const Book& book) {
    require("run error", book.last_error(), std::string{});
    require("closed trades", book.closed_trade_count(), 1u);
    require("closed entry", book.get_trade(0).entry_id, "lot");
}

int failures = 0;

void check(const Example& example, const char* note) {
    const auto& move = example.move;
    const Bar bars[] = {{100, 100, 100, 100, 1, 60000}, {100, 100, 100, 100, 1, 120000},
                        move, {move.close, move.close, move.close, move.close, 1, 240000}};
    cr150_w1::Socket socket;
    Book batch(example, note);
    cr150_w1::install_fd(batch, socket.writer.value, "close");
    batch.run(bars, 4, "1", "1");
    one_row(batch);

    const char* comment = example.close && *note ? note : example.default_comment;
    const auto compare = [&](const char* reader, const Exit& got) {
        if (got.id == example.shown && got.comment == comment) return;
        ++failures;
        std::cerr << "FAIL " << example.name << " note '" << note << "', " << reader
                  << " gave id '" << got.id << "' and comment '" << got.comment
                  << "', expected '" << example.shown << "' and '" << comment << "'\n";
    };
    const auto compare_row = [&](const char* reader, const Trade& row) {
        compare(reader, {row.exit_id, row.exit_comment});
    };
    compare("script", {batch.closed_trade_exit_id(0), batch.closed_trade_exit_comment(0)});
    require("script matches expected id", batch.closed_trade_exit_id_equals(0, example.shown), true);
    require("script matches expected comment", batch.closed_trade_exit_comment_equals(0, comment), true);
    compare("C", c_exit(batch));
    const BacktestEngine& engine = batch;
    // The order tells the cause (pineforge.h). A name the script may also give does not.
    require("margin call", engine.closed_trade_close_cause(0) == PF_CLOSE_CAUSE_LIQUIDATION,
            example.name == std::string("margin call"));
    compare_row("C++", engine.get_report_trade(0));
    const report::EngineReportTradeSourceV1 source(engine);
    compare("trade text", exit_text(source));
    std::ostringstream companion;
    report::write_trade_text_companion(companion, "close", source, 4);
    compare("trade text file", first_exit(companion.str(), 2));
    compare("report sink", sink_exit(batch, socket));

    compare_row("trade", engine.get_trade(0));
    compare_row("closed trade", engine.closed_trade(0));
    compare("ledger", exit_text(report::LedgerTradeSourceV1(batch.ledger())));

    Book live(example, note);
    require("stream start", live.stream_begin(bars, 1, "1", "1"), true);
    for (int i = 1; i < 4; ++i) require("next bar", live.stream_push_bar(bars[i]), true);
    one_row(live);
    int exits = 0;
    for (int i = 0; i < live.stream_order_actions_len(); ++i) {
        const auto& action = live.stream_order_action_at(i);
        if (action.is_entry) continue;
        ++exits;
        require("stream close index", action.closed_trade_index, 0u);
        compare_row("stream close row", live.get_report_trade(static_cast<int>(action.closed_trade_index)));
        require("stream exit comment", action.comment, comment);
    }
    require("stream exits", exits, 1);
    Report snapshot;
    auto* handle = static_cast<BacktestEngine*>(&live);
    require("stream snapshot", strategy_stream_fill_report(
        handle, reinterpret_cast<pf_report_t*>(&snapshot.value)), 0);
    require("stream has a closed row", snapshot.value.trades_len > 0 &&
            snapshot.value.trades && !snapshot.value.trades[0].open_at_end, true);
    compare("live report", c_exit(live));
    require("stream end", live.stream_end(), true);
}
} // namespace

int main() {
    for (const auto& example : examples) {
        for (const char* note : {"", "order note"}) {
            try {
                check(example, note);
            } catch (const std::exception& error) {
                std::cerr << "NOT COMPARED " << example.name << " comment '" << note
                          << "': " << error.what() << '\n';
                return 1;
            }
        }
    }
    return failures ? 1 : 0;
}
