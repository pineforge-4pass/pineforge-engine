// Integration run of the two bracket rules at an entry fill:
// no measured row carries both conditions; both rule sets run in one executable
// (the first rule needs a fill that closes nothing, the second a fill that
// closes the held side). The measured rows run as separate engine runs in one
// process and all must pass; no combined row is made up. The add-open row is
// compared exactly as in its own test, and the reversing-entry rows are those
// of tests/test_reversing_entry_bracket.cpp, included unchanged. The rows and
// expected values come from tests/test_issue_1228_open_fill_order.cpp and
// tests/test_reversing_entry_bracket.cpp; nothing here is measured anew.
#include <iostream>

#define main add_open_stop_rows
#include "test_add_open_stop_keeps_bracket.cpp"
#undef main
#define main reversing_entry_rows
#include "test_reversing_entry_bracket.cpp"
#undef main

int main() {
    const int add_open = add_open_stop_rows();
    const int reversing = reversing_entry_rows();
    if (add_open || reversing) {
        std::cerr << "both-rules FAIL: add-open-stop rows returned " << add_open
                  << ", reversing-entry rows returned " << reversing << "; expected 0 and 0\n";
        return 1;
    }
    std::cout << "both-rules PASS\n";
    return 0;
}
