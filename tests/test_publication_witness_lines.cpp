// The measuring mode of test_publication_witness prints each closed trade on
// one line. The names in it may be long, and what stands behind them follows.
#define PINEFORGE_D2D_PUBLICATION_DUMP
#define main publication_witness_main
#include "test_publication_witness.cpp"
#undef main

int main() {
    const std::string name(3000, 'n');
    Digest digest;
    digest.line("TRADE eid=%s cc=%d", name.c_str(), 7);
    digest.line("END");
    const std::string expected = "TRADE eid=" + name + " cc=7\nEND\n";
    if (digest.dump == expected) return 0;
    std::fprintf(stderr, "FAIL: %zu characters printed, expected %zu\n", digest.dump.size(),
                 expected.size());
    return 1;
}
