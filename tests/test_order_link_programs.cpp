// SPDX-License-Identifier: Apache-2.0
// Replay order programs through the strategy host and compare the trade list,
// including each lot left open. The rows are made up; the private fixture rows
// run in test_order_link_programs_private.cpp.
#include "order_link_replay.hpp"

namespace {
using namespace order_link_replay;

const Table tables[] = {
#include "order_link_programs.inc"
    {"named programs",
     "set\ttest\tn\tcap\tfills at\topen lots\tresting since an earlier bar\tcalls\t"
     "book after each call\torders at the end\ttrades\tclose rule\n"
     "fixed\tfit\tonce\t3\topen\tB+4\t-\tclose:B:all:Q\t0\t1:sell:4:mkt\tS1>1:4\tFIFO\n"
     "fixed\tfit\ttwice\t3\topen\tB+4\t-\tclose:B:all:Q close:B:all:Q\t0 0\t"
     "1:sell:4:mkt\tS1>1:4\tFIFO\n"},
};

struct Trades {
    using Host = Player;
    static constexpr auto test = "test_order_link_programs";
    static constexpr bool has_close_rule = true;
    static constexpr Header header{
        "set\ttest\tn\tcap\tfills at\topen lots\tresting since an earlier bar\tcalls\t"
        "book after each call\torders at the end\ttrades",
        "close rule", "FIFO", "\texits at the end\tcover at the end\tids before\tbars"};

    static Program program(const Words& row) { return Program(row, row.size() == 16); }
    static Result recording(const Program& p, const Words& row) { return recorded(p, row[10]); }

    static void print_recording(trade_print::Record& out, const Program&, const Words& row,
                                const Result& expected) {
        out.recorded.pieces(words(row[10]));
        if (expected.direction || !expected.open)
            out.recorded.end_position = expected.direction * expected.open;
    }

    static void pair(Pairs& pairs, const Words& row, const std::string& verdict) {
        Words setup{row[3], row[4], row[5], row[6], row[7]};
        if (row.size() == 16) setup.insert(setup.end(), {row[13], row[14]});
        pairs.add(std::move(setup), row.back(), row, verdict);
    }
};

// Check the host's settled trades, including the prices the pieces omit.
struct SeedTrades : Trades {
    struct Host : Player {
        using Player::Player;

        void play() {
            Player::play();
            const auto first = static_cast<int>(program().history);
            if (report_trade_count() != first + 2)
                throw NotPlayed("expected two seed trades, got " +
                                std::to_string(report_trade_count() - first));
            const auto a = get_report_trade(first);
            const auto b = get_report_trade(first + 1);
            if (a.entry_comment != "S1" || a.entry_price != 71.25 ||
                b.entry_comment != "S2" || b.entry_price != 76.5)
                throw NotPlayed("expected S1@71.25 S2@76.5, got " +
                    a.entry_comment + "@" + value(a.entry_price) + " " +
                    b.entry_comment + "@" + value(b.entry_price));
            if (a.exit_price != 84 || b.exit_price != 84)
                throw NotPlayed("expected both exits at 84, got " +
                                value(a.exit_price) + " and " + value(b.exit_price));
        }
    };
};

bool seed_trades() {
    char directory[] = "order-seeds-XXXXXX";
    if (!mkdtemp(directory)) {
        std::cout << "NOT COMPARED expected a replay directory, could not create one\n";
        return false;
    }
    const auto path = std::string(directory) + "/lots.tsv";
    std::ofstream table_file(path);
    table_file << Trades::header.required << Trades::header.extension << "\tclose rule\n";
    for (const auto when : {"open", "close"}) {
        table_file << "lots\tfit\t" << when << "\t2\t" << when
                   << "\tA+2 B+5\t-\tclose_all\t0\t-\tS1>1:2 S2>1:5\t-\t-\tD\t"
                      "2025-02-03T12:00Z 81,81,81,81 82,84,82,84 84,85,83,85\tFIFO\n";
    }
    table_file.close();
    std::ofstream prices(path + ".seed.tsv");
    prices << "line\tlot\tentry_price\n"
              "3\tS2\t76.5\n2\tS2\t76.5\n2\tS1\t71.25\n3\tS1\t71.25\n";
    prices.close();
    if (!table_file || !prices) {
        std::cout << "NOT COMPARED expected two writable tables for " << path
                  << ", got replay=" << bool(table_file) << " prices=" << bool(prices) << '\n';
        return false;
    }
    std::ifstream input(path);
    return table<SeedTrades>(input, path, true);
}
} // namespace

template<>
struct order_link_replay::TableInput<Trades> : order_words::ProgramBars {
    using Print = order_words::ProgramRow;

    Program program(const Words& row, Print& print, const order_words::SeedPrices& seeds,
                    std::size_t line) const {
        const bool inline_chart = row.size() == 16;
        const auto* window = inline_chart ? nullptr : find(row);
        if (!inline_chart) print.bars = window ? "recorded" : "set-up";
        Program p(row, inline_chart, window);
        if (window)
            p.cycle.price_seed_slots(p.bars, seeds.for_lots(line, p.seed_count),
                                     p.config.process_orders_on_close);
        else
            p.price_seeds(seeds, line);
        return p;
    }
};

int main() {
    const bool seeds = seed_trades();
    constexpr auto variable = "PINEFORGE_ORDER_PROGRAMS";
    const int result = order_link_replay::replay<Trades>(tables, variable);
    if (const char* paths = std::getenv(variable); paths && *paths) return seeds ? result : 1;
    const bool bars = order_words::check_program_bars("link", [](const std::string& path, const char* output) {
        std::ifstream input(path);
        return order_link_replay::table<Trades>(input, path, false, output);
    });
    return seeds && bars ? result : 1;
}
