// SPDX-License-Identifier: Apache-2.0
//
// The same replay as test_order_link_programs.cpp, on the order programs in
// tests/fixtures/order_link_programs/programs.tsv (private fixtures). Each
// table starts with a line "#table <name>", then its tab-separated header line
// and one line per program. A missing or malformed file fails the test.
#include "order_link_replay.hpp"

#include <cstddef>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <string>
#include <vector>

#ifndef PINEFORGE_ORDER_LINK_PROGRAMS_FIXTURE_DIR
#error "PINEFORGE_ORDER_LINK_PROGRAMS_FIXTURE_DIR must name tests/fixtures/order_link_programs"
#endif

namespace {
using namespace order_link_replay;

struct Trades {
    using Host = Player;
    static constexpr auto test = "test_order_link_programs_private";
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

// The tables, in file order, and the program count each must hold.
struct Expected {
    const char* name;
    std::size_t programs;
};
constexpr Expected expected_tables[] = {
    {"absent exits", 1}, {"programs", 300}, {"closes", 300}, {"exits", 300}};

struct Section {
    std::string name, text;
    std::size_t programs = 0;
};

// Reads the fixture; on failure returns false with the reason in `error`.
bool load(const std::string& path, std::vector<Section>& sections, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "cannot open " + path;
        return false;
    }
    const std::string mark = "#table ";
    const std::string short_header =
        std::string(Trades::header.required) + "\t" + Trades::header.last;
    const std::string long_header = std::string(Trades::header.required) +
        Trades::header.extension + "\t" + Trades::header.last;
    std::string line;
    std::size_t line_number = 0;
    std::size_t columns = 0;
    bool header_next = false;
    while (std::getline(in, line)) {
        ++line_number;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto where = path + ":" + std::to_string(line_number) + ": ";
        if (line.compare(0, mark.size(), mark) == 0) {
            if (header_next || (!sections.empty() && !sections.back().programs)) {
                error = where + "the table before has no programs";
                return false;
            }
            sections.push_back({line.substr(mark.size()), {}});
            header_next = true;
            continue;
        }
        if (sections.empty()) {
            error = where + "expected a '#table <name>' line first";
            return false;
        }
        if (line.empty()) {
            error = where + "empty line";
            return false;
        }
        const auto width = split(line, '\t').size();
        auto& section = sections.back();
        if (header_next) {
            if (line != short_header && line != long_header) {
                error = where + "the header of table '" + section.name + "' is not a program header";
                return false;
            }
            columns = width;
            header_next = false;
        } else if (width != columns) {
            error = where + "expected " + std::to_string(columns) + " fields, read " +
                    std::to_string(width);
            return false;
        } else {
            ++section.programs;
        }
        section.text += line + '\n';
    }
    if (in.bad() || !in.eof()) {
        error = path + ": read error after line " + std::to_string(line_number);
        return false;
    }
    if (header_next || (!sections.empty() && !sections.back().programs)) {
        error = path + ": the last table has no programs";
        return false;
    }
    if (sections.size() != std::size(expected_tables)) {
        error = path + ": expected " + std::to_string(std::size(expected_tables)) +
                " tables, read " + std::to_string(sections.size());
        return false;
    }
    for (std::size_t i = 0; i < sections.size(); ++i) {
        const auto& want = expected_tables[i];
        if (sections[i].name != want.name || sections[i].programs != want.programs) {
            error = path + ": expected table " + std::to_string(i + 1) + " '" + want.name +
                    "' with " + std::to_string(want.programs) + " programs, read '" +
                    sections[i].name + "' with " + std::to_string(sections[i].programs);
            return false;
        }
    }
    return true;
}
} // namespace

// The fixture tables carry their bars inline or use the set-up chart.
template<>
struct order_link_replay::TableInput<Trades> {
    using Print = order_words::ProgramRow;

    bool load(const std::string&) { return true; }

    Program program(const Words& row, Print& print, const order_words::SeedPrices& seeds,
                    std::size_t line) const {
        const bool inline_chart = row.size() == 16;
        if (!inline_chart) print.bars = "set-up";
        Program p(row, inline_chart);
        p.price_seeds(seeds, line);
        return p;
    }
};

int main() {
    const std::string path =
        std::string(PINEFORGE_ORDER_LINK_PROGRAMS_FIXTURE_DIR) + "/programs.tsv";
    std::vector<Section> sections;
    std::string error;
    if (!load(path, sections, error)) {
        std::cout << "FAIL: private fixture: " << error << '\n';
        return 1;
    }
    bool good = true;
    const auto output = trade_print::output();
    for (const auto& section : sections) {
        std::istringstream input(section.text);
        if (!order_link_replay::table<Trades>(input, section.name, true, output)) good = false;
    }
    return good ? 0 : 1;
}
