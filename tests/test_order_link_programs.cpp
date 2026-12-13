// SPDX-License-Identifier: Apache-2.0
// Recorded on TradingView: the trade list, including each lot left open.
#include "order_link_replay.hpp"

namespace {
using namespace order_link_replay;

const Table tables[] = {
#include "order_link_programs.inc"
};

struct Trades {
    using Host = Player;
    static constexpr bool has_close_rule = true;
    static constexpr const char* header = "a version 3.6 header";

    static unsigned columns(const std::string& line) {
        const std::string prefix =
            "set\ttest\tn\tcap\tfills at\topen lots\tresting since an earlier bar\tcalls\t"
            "book after each call\torders at the end\ttrades";
        if (line == prefix + "\tclose rule") return 12;
        if (line == prefix + "\texits at the end\tcover at the end\tids before\tbars\tclose rule")
            return 16;
        return 0;
    }

    static Program program(const Words& row) { return Program(row, row.size() == 16); }
    static Result recording(const Program& p, const Words& row) { return recorded(p, row[10]); }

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
