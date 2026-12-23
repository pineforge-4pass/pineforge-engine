#pragma once
#include <pineforge/order_machine.hpp>

#include <initializer_list>

// Takes orders, calls and exits off a book by their numbers, as a program's cancel does.
struct CancelByNumber : pineforge::order_machine::Machine {
    static void from(Machine& book, std::initializer_list<pineforge::order_machine::Ticket> numbers) {
        pineforge::order_machine::storage::Index<> selected((book.*&CancelByNumber::match_pool)());
        for (const auto number : numbers) selected.insert(number);
        (book.*&CancelByNumber::remove_selected)(selected, nullptr, false);
    }
};

inline void cancel_by_number(pineforge::order_machine::Machine& book,
                             std::initializer_list<pineforge::order_machine::Ticket> numbers) {
    CancelByNumber::from(book, numbers);
}
