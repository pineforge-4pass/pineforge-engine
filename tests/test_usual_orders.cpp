// The libraries can be compiled from counts that are taken while tools/usual_orders.cpp runs,
// and no other build compiles that program. So a change that it can't follow has to show
// here, not on the day of a release: it compiles, each of its strategies runs to its end, and
// each but the two that only hold or wait closes trades.
#define main usual_orders
#include "../tools/usual_orders.cpp"
#undef main

int main() {
    char program[] = "usual_orders", every_kind[] = "", bars[] = "5000";
    char* words[] = {program, every_kind, bars, nullptr};
    return usual_orders(3, words);
}
