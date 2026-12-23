// SPDX-License-Identifier: Apache-2.0
// The machine only calls the functions that it is handed. So a round copies none of them and
// leaves none to take down: a receiver that counts its copies goes through rounds of 4 and of
// 400 orders. Then the borrowed function itself. It calls the very object that it was given,
// and it is empty where there is nothing to call.
#include <pineforge/order_machine.hpp>

#include <cstddef>
#include <functional>
#include <iostream>
#include <string>
#include <type_traits>

namespace {
namespace om = pineforge::order_machine;
using om::Machine;
using pineforge::detail::Borrowed;

int failures = 0;
void check(bool good, const char* what) {
    if (good) return;
    ++failures;
    std::cerr << "FAIL: " << what << '\n';
}

template<class... Functions>
constexpr bool two_words = ((std::is_trivially_copyable_v<Functions>
                             && std::is_trivially_destructible_v<Functions>
                             && sizeof(Functions) == 2 * sizeof(void*)) && ...);

// Takes every turn as its order was placed.
struct Receiver {
    std::size_t& copies;
    std::size_t& turns;
    Receiver(std::size_t& copied, std::size_t& taken) : copies(copied), turns(taken) {}
    Receiver(const Receiver& other) : copies(other.copies), turns(other.turns) { ++copies; }
    void operator()(const om::Order& order, double raw, double price, const Machine::Preferred& first,
                    const Machine::Take& take, std::size_t pending) const {
        ++turns;
        Machine::as_placed(order, raw, price, first, take, pending);
    }
};
struct Admits {
    std::size_t& copies;
    explicit Admits(std::size_t& copied) : copies(copied) {}
    Admits(const Admits& other) : copies(other.copies) { ++copies; }
    bool operator()(const om::Order&) const { return true; }
};

void round_of(std::size_t orders) {
    Machine machine({1, 1});
    machine.jump(100);
    machine.start();
    for (std::size_t i = 0; i < orders; ++i) {
        const auto name = std::to_string(i + 1);
        machine.place(machine.quote({name, name}, om::Side::Buy, 1, {}));
    }
    std::size_t copies = 0, turns = 0;
    const Receiver receive(copies, turns);
    const Admits admits(copies);
    const auto fills = machine.jump(101, receive, admits);
    check(fills.size() == orders && turns == orders, "each order has its turn");
    check(copies == 0, "a round copies no function");
}

// Can be neither copied nor moved.
struct Counter {
    int sum = 0;
    Counter() = default;
    Counter(const Counter&) = delete;
    int operator()(int add) { return sum += add; }
};
int plus_one(int value) { return value + 1; }

void the_function_itself() {
    using Adds = Borrowed<int(int)>;
    Counter counter;
    const Adds one = counter, other = std::ref(counter), third = std::cref(other);
    check(one(1) == 1 && other(2) == 3 && third(3) == 6 && counter.sum == 6, "all call the one object");
    const Borrowed<void(int)> silent = counter;
    silent(4);
    check(counter.sum == 10, "an answer that nobody wants is dropped");

    const std::string text(100, 'x');
    const auto itself = [](const std::string& given) -> const std::string& { return given; };
    const Borrowed<const std::string&(const std::string&)> through = itself;
    check(&through(text) == &text, "what is handed on is the argument itself");

    std::function<int(int)> owner;
    int (*pointer)(int) = nullptr;
    check(!Adds{} && !Adds(owner) && !Adds(pointer), "nothing to call is an empty function");
    owner = plus_one;
    pointer = plus_one;
    check(Adds(owner)(1) == 2 && Adds(pointer)(2) == 3 && Adds(plus_one)(3) == 4, "owners and plain functions");

    Adds later;
    check(!later, "empty until it is given one");
    later = counter;
    check(later && later(5) == 15, "a function with a name can be given later");
    check(!std::is_assignable_v<Adds&, Counter>, "one without a name cannot, it would be gone");
}
} // namespace

int main() {
    check(two_words<Machine::Preferred, Machine::Affected, Machine::AtTurn, Machine::Eligible>,
          "a turn hands on where its functions lie and how they are called");
    round_of(4);
    round_of(400);
    the_function_itself();
    if (!failures) std::cout << "borrowed functions: ok\n";
    return failures ? 1 : 0;
}
