// Both bracket rules at an entry fill hold in the same build: the add whose
// opening print reaches the standing bracket's stop leaves that bracket alone,
// and a reversing market entry's bracket leg stays live on its fill bar.
// No measured row has both conditions in one run (the first needs a fill that
// closes nothing, the second a fill that closes the held side), so the two
// measured rows run side by side in one process and both must pass. Their rows
// and expected fills come from tests/test_issue_1228_open_fill_order.cpp and
// tests/test_reversing_entry_bracket.cpp; nothing here is measured anew.
#define main add_open_stop_rows
#include "test_add_open_stop_keeps_bracket.cpp"
#undef main
#define main reversal_fill_bar_rows
#include "test_reversal_fill_bar_leg.cpp"
#undef main

int main() {
    const int add_open = add_open_stop_rows();
    const int reversal = reversal_fill_bar_rows();
    if (add_open || reversal) {
        std::cerr << "both-rules FAIL: add-open-stop rows returned " << add_open
                  << ", reversal fill-bar rows returned " << reversal << "; expected 0 and 0\n";
        return 1;
    }
    std::cout << "both-rules PASS\n";
    return 0;
}
