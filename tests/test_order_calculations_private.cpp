// SPDX-License-Identifier: Apache-2.0
//
// The same compare as test_order_calculations.cpp, on the programs in
// tests/fixtures/order_calculations/programs.tsv (private fixtures). The file
// is tab-separated: a header line, then one program per line with the fields
// account, cap, orders on close, ids before, lots before, bars, calls, fills,
// calculations, position at each close and first extreme. A field that holds
// several words keeps them as they are. An account of "-" marks a program
// without an account; its lots before and first extreme are "-". A program
// with an account has "-" calculations, and a first extreme of "-" means
// none. A missing or malformed file fails the test.
#include "order_calculations_compare.hpp"

#include <cstddef>
#include <string>
#include <vector>

#ifndef PINEFORGE_ORDER_CALCULATIONS_FIXTURE_DIR
#error "PINEFORGE_ORDER_CALCULATIONS_FIXTURE_DIR must name tests/fixtures/order_calculations"
#endif

namespace {
constexpr std::size_t kProgramCount = 29;
constexpr std::size_t kFieldCount = 11;
constexpr const char* kHeader =
    "account\tcap\torders on close\tids before\tlots before\tbars\tcalls\tfills"
    "\tcalculations\tposition at each close\tfirst extreme";

// Reads the fixture; on failure returns false with the reason in `error`.
bool load(const std::string& path, std::vector<Program>& programs, std::string& error) {
    std::ifstream in(path);
    if (!in) {
        error = "cannot open " + path;
        return false;
    }
    std::string line;
    std::size_t n = 0;
    while (std::getline(in, line)) {
        ++n;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        const auto where = path + ":" + std::to_string(n);
        if (n == 1) {
            if (line != kHeader) {
                error = where + ": the header is not '" + kHeader + "'";
                return false;
            }
            continue;
        }
        const auto cells = split(line, '\t');
        if (cells.size() != kFieldCount || std::find(cells.begin(), cells.end(), "") != cells.end()) {
            error = where + ": a program needs " + std::to_string(kFieldCount) + " nonempty fields, got "
                    + std::to_string(cells.size());
            return false;
        }
        if (cells[0] == "-") {
            if (cells[4] != "-" || cells[10] != "-") {
                error = where + ": a program without an account has '-' lots before and first extreme";
                return false;
            }
            programs.emplace_back(cells[1], cells[2], cells[3], cells[5], cells[6], cells[7], cells[8],
                                  cells[9]);
        } else {
            if (cells[8] != "-") {
                error = where + ": a program with an account has '-' calculations";
                return false;
            }
            programs.emplace_back(cells[0], cells[1], cells[2], cells[3], cells[4], cells[5], cells[6],
                                  cells[7], cells[9], cells[10] == "-" ? std::string{} : cells[10]);
        }
    }
    if (in.bad() || !in.eof()) {
        error = path + ": read error after line " + std::to_string(n);
        return false;
    }
    if (n == 0) {
        error = path + ": the file is empty";
        return false;
    }
    if (programs.size() != kProgramCount) {
        error = path + ": expected " + std::to_string(kProgramCount) + " programs, read "
                + std::to_string(programs.size());
        return false;
    }
    return true;
}
} // namespace

int main() {
    const std::string path = std::string(PINEFORGE_ORDER_CALCULATIONS_FIXTURE_DIR) + "/programs.tsv";
    std::vector<Program> programs;
    std::string error;
    if (!load(path, programs, error)) {
        std::cerr << "FAIL: private fixture: " << error << '\n';
        return 1;
    }
    return compare_programs(programs, "private calculations", "test_order_calculations_private") ? 0 : 1;
}
