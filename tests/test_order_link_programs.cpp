// SPDX-License-Identifier: Apache-2.0
// Recorded on TradingView: the trade list, including each lot left open.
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
} // namespace

int main() {
    return order_link_replay::replay<Trades>(tables, "PINEFORGE_ORDER_PROGRAMS");
}
