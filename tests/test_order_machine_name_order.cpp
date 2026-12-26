// SPDX-License-Identifier: Apache-2.0
// An exit for all lots goes through them in the order of their names in the run's table: by the place
// that a name's hash gives it, in one place the youngest first, and where eight or more share a place in
// the order of a tree. How the table lies in memory and in its file must not show there. The sums below
// were taken from the program before its names were laid in buckets.
#include <pineforge/order_machine.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
using namespace pineforge::order_machine;
using pineforge::QuantityIntent;
using Numbers = std::vector<std::size_t>; // of lots, as they stand in the book

struct Book final : Machine {
    Book() : Machine({1, 1}) {
        state().seen.pool()->configure(std::size_t{64} << 20);
        start_calculation(100);
    }
    void buy(const std::string& name) {
        place(quote({"in", name}, Side::Buy, 1, {}));
        jump(100);
        start_calculation(100);
    }
    // The lots by the turns that they get from an exit for all of them.
    Numbers by_name() {
        protect({{"out", "out"}, {}, QuantityIntent::all(), {{Price::Limit, 200}}});
        std::vector<std::pair<Ticket, std::size_t>> turns;
        for (std::size_t i = 0; i < lots().size(); ++i) turns.push_back({lots()[i].exits.at(0).work.at(0).place, i});
        std::sort(turns.begin(), turns.end());
        storage::Index<> call(match_pool());
        call.insert(cover().back().number);
        cancel_selected(call, nullptr);
        Numbers found;
        for (const auto& turn : turns) found.push_back(turn.second);
        return found;
    }
};

std::uint64_t sum_of(const Numbers& lots) {
    std::uint64_t sum = 14695981039346656037u;
    for (const auto lot : lots) sum = (sum ^ lot) * 1099511628211u;
    return sum;
}

std::string counted(std::size_t number) { return "L" + std::to_string(1000 + number); }

std::string scattered(std::size_t number) {
    std::ostringstream name;
    name << std::hex << static_cast<std::uint32_t>(number + 1) * 0x9E3779B1u;
    return name.str();
}

// 31 * 'A' + 'a' is 31 * 'B' + 'B', so all these names have one hash.
std::string one_hash(std::size_t number) {
    std::string name;
    for (int bit = 11; bit >= 0; --bit) name += ((number >> bit) & 1) ? "BB" : "Aa";
    return name;
}

std::uint32_t hash_of(const std::string& name) {
    std::uint32_t hash = 0;
    for (const unsigned char letter : name) hash = 31 * hash + letter;
    return hash ^ (hash >> 16);
}

// The names out of `from` whose hashes fit. `fits` is also told how many there are already.
template<class From, class Fits>
std::string chosen(std::size_t number, From from, Fits fits) {
    static std::vector<std::string> names; // of one kind only, for each `fits` has a type of its own
    static std::size_t tried = 0;
    while (names.size() <= number) {
        const std::string name = from(tried++);
        if (fits(hash_of(name), names.size())) names.push_back(name);
    }
    return names[number];
}

// Hashes that end in the same eight bits. They part only in the bits ahead of these.
std::string ends_alike(std::size_t number) {
    return chosen(number, [](std::size_t tried) { return "s" + std::to_string(tried); },
                  [](std::uint32_t hash, std::size_t) { return (hash & 0xFF) == 0x5A; });
}

std::string mixed(std::size_t number) {
    switch (number % 4) {
    case 0: return ends_alike(number / 4);
    case 1: return one_hash(number / 4);
    case 2: return scattered(number);
    default: return counted(number);
    }
}

std::string alike_first(std::size_t number) { return number < 40 ? ends_alike(number) : scattered(number); }

// Hashes that end in the same four bits. So eight names share a place of a table with 16 places, and they
// stand in several buckets.
std::string few_bits_alike(std::size_t number) {
    return chosen(number, scattered, [](std::uint32_t hash, std::size_t) { return (hash & 15) == 10; });
}

// Forty names whose hashes end in the same six bits, and behind them none that does. So nobody asks for the
// tree of the forty while the table grows, and 14 names for each of the 63 other ends are not enough.
std::string left_alone(std::size_t number) {
    return chosen(number, scattered,
                  [](std::uint32_t hash, std::size_t have) { return ((hash & 63) == 26) == (have < 40); });
}

constexpr std::array<std::size_t, 4> sizes{13, 60, 500, 2000};
struct Kind {
    const char* what;
    std::string (*name)(std::size_t);
    std::array<std::uint64_t, sizes.size()> known;
};
const Kind kinds[] = {
    {"a number that counts up", counted,
     {16896323536738017119u, 2394248589021081037u, 13704825079475292673u, 4929142333743211775u}},
    {"hashes that lie apart", scattered,
     {693776807337061623u, 9860791597771648641u, 15026569020714519041u, 9074787897403915211u}},
    {"one hash", one_hash,
     {15485393748753552257u, 7310477136362723863u, 9210609853886493141u, 18120068109946488085u}},
    {"hashes that end alike", ends_alike,
     {16700475166065644011u, 2926090901546230917u, 17243172787197665091u, 4648008818131582171u}},
    {"forty of these, then others", alike_first,
     {16700475166065644011u, 7356339868422684029u, 18254366066918788515u, 394276332243257185u}},
    {"all of them mixed", mixed,
     {8776136690754100609u, 796130934660724607u, 9556641500541100515u, 15861210431461660305u}},
    {"hashes that end alike in four bits", few_bits_alike,
     {13216239624187664173u, 6415529114374280539u, 16740520543902496453u, 834553396834067785u}},
    {"forty with one end, then none", left_alone,
     {16534518876375558909u, 2379551804954347547u, 3348749275338378683u, 17215429223363597765u}},
};

// Names open a lot each. Now and then a close names one of them, so the table also grows between two
// new names.
bool same_order(const Kind& kind) {
    Book book;
    std::mt19937 random(7);
    std::size_t names = 0;
    bool same = true;
    for (std::size_t i = 0; i < sizes.size(); ++i) {
        while (names < sizes[i]) {
            book.buy(kind.name(names++));
            if (random() % 3 == 0) book.prepare_close(Scope{kind.name(random() % names)});
        }
        if (book.lots().size() != names || book.state().seen.size() != names)
            throw std::runtime_error("NOT COMPARED: each name must have a lot of its own");
        const auto lots = book.by_name();
        const auto sum = sum_of(lots);
        std::cout << kind.what << ", " << names << " names in " << book.state().name_places << " places: " << sum
                  << '\n';
        same &= sum == kind.known[i];
        // Put back as it was saved, the book goes on in the same order. It gets all its names before the
        // first question for their order. The book itself was asked at each size.
        Book again;
        again.restore(book.state());
        // That question would also put right a tree that stands in the wrong bucket. So each name is looked
        // for ahead of it.
        for (std::size_t number = 0; number < names; ++number)
            if (again.state().seen_at.find({0, kind.name(number)}) != number)
                throw std::runtime_error("a restored book must find each name at its number");
        if (again.by_name() != lots) throw std::runtime_error("a restored book must keep the order of its names");
    }
    return same;
}
} // namespace

int main() {
    try {
        bool same = true;
        for (const auto& kind : kinds) same &= same_order(kind);
        if (!same) throw std::runtime_error("an exit for all lots must go through them in the order that it had");
    } catch (const std::exception& error) {
        std::cerr << "test_order_machine_name_order: " << error.what() << '\n';
        return 1;
    }
}
