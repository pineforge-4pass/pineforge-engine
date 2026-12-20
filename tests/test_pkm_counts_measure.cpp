// Print the native book and full journal values beside their 1.16.0 targets.
#include "native_event_rows_fixture.hpp"
#include "native_match_band_fixture.hpp"
#include "native_match_book_fixture.hpp"

#include <cstdint>
#include <iomanip>
#include <iostream>
#include <string>

namespace {
using k3_book::BookConfig;
using k3_book::BookHost;
using k3_book::Outcome;
using k3_book::Path;

struct BookCounts {
    long applied;
    int trades;
    std::size_t events;
    std::uint64_t trades_digest;
    std::uint64_t events_digest;
};

void digest(std::uint64_t word) {
    std::cout << "0x" << std::hex << std::setfill('0') << std::setw(16) << word << std::dec;
}

void print_book(const BookCounts& book) {
    std::cout << " applied=" << book.applied << " trades=" << book.trades
              << " events=" << book.events << " trades_digest=";
    digest(book.trades_digest);
    std::cout << " events_digest=";
    digest(book.events_digest);
}

void print_record(const event_rows::Record& record) {
    std::cout << " rows=" << record.rows << " commands=" << record.commands
              << " drivers=" << record.drivers << " accounts=" << record.accounts
              << " digest=";
    digest(record.digest);
}

bool measured(const Outcome& outcome) {
    if (outcome.completed && outcome.error.empty()) return true;
    std::cout << " NOT COMPARED: "
              << (outcome.error.empty() ? "run incomplete"
                                        : outcome.error.substr(0, outcome.error.find_first_of("\r\n")));
    return false;
}

void book(int row, const BookConfig& config, const Outcome& outcome, const BookCounts& target) {
    std::cout << "row=" << row << " seed=" << config.seed;
    if (measured(outcome)) {
        print_book({outcome.applied, outcome.trades, outcome.events,
                    outcome.trades_digest, outcome.events_digest});
        if (outcome.trades != target.trades || outcome.events != target.events)
            std::cout << " NOT COMPARED: sequence lengths differ";
    }
    std::cout << " target=1.16.0";
    print_book(target);
    std::cout << '\n';
}

void journal(const BookConfig& config, const event_rows::Record& target) {
    BookHost host(config);
    const auto outcome = k3_book::run_book(host, config);
    std::cout << "row=9 seed=" << config.seed;
    if (measured(outcome)) {
        const auto actual = event_rows::record(host.native_events(0));
        print_record(actual);
        if (actual.rows != target.rows || actual.commands != target.commands
            || actual.drivers != target.drivers || actual.accounts != target.accounts)
            std::cout << " NOT COMPARED: journal counts differ";
    }
    std::cout << " target=1.16.0";
    print_record(target);
    std::cout << '\n';
}
} // namespace

int main() {
    const BookConfig mixed{101, 5, 150, Path::Lower, true, true};
    BookHost host(mixed);
    book(4, mixed, k3_book::run_book(host, mixed),
         {446, 309, 4636, 0xd46895e4cb220464ULL, 0x2f871fcdc8768b61ULL});

    const BookConfig edge{11, 6, 120, Path::None, false, false};
    const auto tape = k3_book::make_tape(edge);
    l5_band::EdgeHost edges(edge, tape);
    book(6, edge, l5_band::run_edges(edges, edge, tape),
         {470, 343, 3189, 0xfc50af70e6fbd178ULL, 0x50636c7134e712ddULL});

    journal({101, 5, 60, Path::Lower, false, false},
            {889, 564, 240, 85, 0x1f9ed57a1e3b3980ULL});
    journal({303, 40, 40, Path::None, true, false},
            {7928, 6910, 160, 858, 0x6dcae2e18cbfc033ULL});
    journal({404, 20, 40, Path::Synthesized, false, true},
            {1162, 833, 160, 169, 0x53aa0ab250ce515eULL});
}
